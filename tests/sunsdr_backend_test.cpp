#include "core/backends/sunsdr/SunSdrBackend.h"
#include "core/backends/HostSpectrumCalibration.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QJsonObject>
#include <QJsonArray>
#include <QThread>
#include <QUdpSocket>

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>

using namespace AetherSDR;
using namespace AetherSDR::sunsdr;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", message);
    if (!condition) ++failures;
}

bool spinUntil(const std::function<bool()>& done, int timeoutMs = 5000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired())
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

QByteArray iqFrame(std::uint16_t sequence, std::uint8_t receiver = 0)
{
    QByteArray bytes(static_cast<qsizetype>(kIqDatagramBytes), 0);
    bytes[0] = 0x32; bytes[1] = static_cast<char>(0xff);
    bytes[2] = static_cast<char>(0xfe); bytes[3] = static_cast<char>(0xff);
    bytes[4] = static_cast<char>(0xb0); bytes[5] = 0x04;
    bytes[6] = static_cast<char>(sequence); bytes[7] = static_cast<char>(sequence >> 8);
    bytes[8] = receiver == 0 ? 1 : 2;
    bytes[9] = static_cast<char>(receiver);
    return bytes;
}

std::uint64_t frequencyTenths(const QByteArray& command)
{
    std::uint64_t value = 0;
    for (int byte = 0; byte < 8; ++byte)
        value |= static_cast<std::uint64_t>(
            static_cast<unsigned char>(command.at(18 + byte))) << (8 * byte);
    return value;
}

class FakeRadio final : public QObject {
public:
    FakeRadio()
    {
        streamClock.start();
        control.bind(QHostAddress::LocalHost, 0);
        stream.bind(QHostAddress::LocalHost, 0);
        connect(&control, &QUdpSocket::readyRead, this, [this]() {
            while (control.hasPendingDatagrams()) {
                QNetworkDatagram request = control.receiveDatagram();
                commands.append(static_cast<unsigned char>(request.data().at(2)));
                datagrams.append(request.data());
                if (request.data().size() > 18
                    && static_cast<unsigned char>(request.data().at(2)) == 0x06) {
                    sawMoxOn = static_cast<unsigned char>(request.data().at(18)) != 0;
                }
                control.writeDatagram(request.data(), request.senderAddress(), request.senderPort());
            }
        });
        connect(&stream, &QUdpSocket::readyRead, this, [this]() {
            while (stream.hasPendingDatagrams()) {
                const QByteArray data = stream.receiveDatagram().data();
                streamDatagrams.append(data);
                if (data.size() > 2
                    && static_cast<unsigned char>(data.at(2)) == 0xfd) {
                    if (!sawMoxOn) {
                        ++activeIqBeforeMox;
                    }
                    txArrivalNs.append(streamClock.nsecsElapsed());
                }
            }
        });
    }
    QUdpSocket control;
    QUdpSocket stream;
    QList<int> commands;
    QList<QByteArray> datagrams;
    QList<QByteArray> streamDatagrams;
    QList<qint64> txArrivalNs;
    QElapsedTimer streamClock;
    bool sawMoxOn = false;
    int activeIqBeforeMox = 0;
};
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    {
        SunSdrBackend restoredBackend;
        RestoredRadioState restored;
        restored.rfFrequencyHz = 7'074'000.0;
        restored.mode = QStringLiteral("DIGU");
        restored.filterLowHz = 200;
        restored.filterHighHz = 3200;
        restored.agcMode = QStringLiteral("slow");
        restored.agcThreshold = 47;
        restored.extension.insert(QStringLiteral("rfGain"),
            QJsonObject{{QStringLiteral("frontEndState"), 1},
                        {QStringLiteral("rxAntenna"), QStringLiteral("ANT2")}});
        restored.sampleRateHz = 78'125;
        restored.extension.insert(QStringLiteral("meterCalibrationTrimDb"), 4.5);
        restored.extension.insert(QStringLiteral("tuningStepHz"), 2'500);
        restored.extension.insert(QStringLiteral("panDbmRange"),
            QJsonObject{{QStringLiteral("minDbm"), -125.0},
                        {QStringLiteral("maxDbm"), -45.0}});
        restored.extension.insert(QStringLiteral("rx1Audio"), QJsonObject{
            {QStringLiteral("muted"), false},
            {QStringLiteral("audioGain"), 0.37},
            {QStringLiteral("audioPan"), 50}});
        restored.extension.insert(QStringLiteral("rx1SubSlice"), QJsonObject{
            {QStringLiteral("enabled"), true},
            {QStringLiteral("frequencyHz"), 7'096'000.0},
            {QStringLiteral("mode"), QStringLiteral("LSB")},
            {QStringLiteral("filterLowHz"), -2800},
            {QStringLiteral("filterHighHz"), -100},
            {QStringLiteral("agcMode"), QStringLiteral("fast")},
            {QStringLiteral("agcThreshold"), 52},
            {QStringLiteral("muted"), false},
            {QStringLiteral("audioGain"), 0.73},
            {QStringLiteral("audioPan"), 68}});
        restored.extension.insert(QStringLiteral("txSetpoints"), QJsonObject{
            {QStringLiteral("bands"), QJsonObject{
                {QStringLiteral("40m"), QJsonObject{
                    {QStringLiteral("drivePercent"), 17},
                    {QStringLiteral("tunePercent"), 4},
                    {QStringLiteral("filterLowHz"), -2800},
                    {QStringLiteral("filterHighHz"), -200},
                    {QStringLiteral("micGain"), 61},
                    {QStringLiteral("monitorEnabled"), true},
                    {QStringLiteral("monitorLevel"), 22},
                    {QStringLiteral("processorEnabled"), true},
                    {QStringLiteral("processorLevel"), 2},
                    {QStringLiteral("antenna"), QStringLiteral("A3")},
                    {QStringLiteral("externalPaEnabled"), false},
                    {QStringLiteral("txCfirEnabled"), false},
                }},
            }},
        });
        restoredBackend.applyRestoredState(restored);
        const QVariantMap spectrum = restoredBackend.capabilities().extensions;
        check(spectrum.value("spectrum.units").toString() == QStringLiteral("dBm/Hz")
              && std::abs(spectrum.value("spectrum.displayShiftDb").toDouble()
                    - HostSpectrumCalibration::densityOffsetDb(312500.0, 8192,
                        18.98, 10.0, 4.5)) < 1e-9,
              "restored spectrum calibration includes attenuation and operator trim");

        const RestoredRadioState roundTrip = restoredBackend.currentOperatingState();
        check(roundTrip.rfFrequencyHz == 7'074'000.0
              && roundTrip.mode == QLatin1String("DIGU")
              && roundTrip.filterLowHz == 200 && roundTrip.filterHighHz == 3200,
              "restores and captures frequency, mode, and passband");
        check(roundTrip.agcMode == QLatin1String("slow") && roundTrip.agcThreshold == -112,
              "restores and captures AGC mode and gain");
        {
            // Out of the amateur bands (GEN) above 2 m: still restored.
            SunSdrBackend gen;
            RestoredRadioState genState;
            genState.rfFrequencyHz = 149'200'000.0;
            genState.mode = QStringLiteral("NFM");
            gen.applyRestoredState(genState);
            check(gen.currentOperatingState().rfFrequencyHz == 149'200'000.0,
                  "restores a GEN-band frequency above 2 m (149.2 MHz)");
        }
        check(roundTrip.extension.value(QStringLiteral("rfGain")).toObject()
                  .value(QStringLiteral("frontEndState")).toInt() == 1,
              "restores and captures the shared SunSDR ATT/PRE selector");
        check(roundTrip.extension.value(QStringLiteral("rfGain")).toObject()
                  .value(QStringLiteral("rxAntenna")).toString() == QLatin1String("ANT2")
              && roundTrip.sampleRateHz == 78'125,
              "restores antenna selection and visible spectrum span");
        check(std::abs(roundTrip.extension.value(
                  QStringLiteral("meterCalibrationTrimDb")).toDouble() - 4.5) < 1.0e-9,
              "restores and captures per-radio S-meter calibration trim");
        check(roundTrip.extension.value(QStringLiteral("tuningStepHz")).toInt() == 2'500,
              "restores and captures the tuning step");
        const QJsonObject restoredRange = roundTrip.extension.value(
            QStringLiteral("panDbmRange")).toObject();
        check(restoredRange.value(QStringLiteral("minDbm")).toDouble() == -125.0
              && restoredRange.value(QStringLiteral("maxDbm")).toDouble() == -45.0,
              "restores and captures panadapter high/low levels");
        const QJsonObject restoredRx1Audio = roundTrip.extension.value(
            QStringLiteral("rx1Audio")).toObject();
        check(std::abs(restoredRx1Audio.value(
                  QStringLiteral("audioGain")).toDouble() - 0.37) < 1.0e-6
              && restoredRx1Audio.value(QStringLiteral("audioPan")).toInt() == 50,
              "restores and captures the primary RX volume and balance");
        {
            const QJsonArray gainBands = restoredRx1Audio.value(
                QStringLiteral("gainBands")).toArray();
            check(gainBands.size() == 4
                      && std::abs(gainBands[0].toObject().value(QStringLiteral("40m"))
                                      .toDouble(-1.0) - 0.37) < 1.0e-6
                      && std::abs(gainBands[1].toObject().value(QStringLiteral("40m"))
                                      .toDouble(-1.0) - 0.73) < 1.0e-6,
                  "a pre-per-band volume is adopted by the band each slice is on");
            SunSdrBackend bandAudio;
            RestoredRadioState bandState;
            bandState.rfFrequencyHz = 145'500'000.0;
            bandState.extension.insert(QStringLiteral("rx1Audio"), QJsonObject{
                {QStringLiteral("audioGain"), 0.80},
                {QStringLiteral("gainBands"), QJsonArray{
                    QJsonObject{{QStringLiteral("2m"), 0.12}, {QStringLiteral("40m"), 0.60},
                                {QStringLiteral("20m"), 7.0},
                                {QStringLiteral("bad"), QStringLiteral("0.5")}}}}});
            bandAudio.applyRestoredState(bandState);
            const QJsonObject savedAudio = bandAudio.currentOperatingState().extension
                .value(QStringLiteral("rx1Audio")).toObject();
            const QJsonObject savedBands = savedAudio.value(QStringLiteral("gainBands"))
                .toArray()[0].toObject();
            check(bandAudio.appliedAudioGainPercent(0) == 12
                      && std::abs(savedAudio.value(QStringLiteral("audioGain")).toDouble() - 0.12) < 1.0e-6
                      && std::abs(savedBands.value(QStringLiteral("2m")).toDouble() - 0.12) < 1.0e-6
                      && std::abs(savedBands.value(QStringLiteral("40m")).toDouble() - 0.60) < 1.0e-6
                      && savedBands.value(QStringLiteral("20m")).toDouble() == 1.0
                      && !savedBands.contains(QStringLiteral("bad")),
                  "restore starts on the restored band's own volume, bounds and validates the map");
        }
        const QJsonObject restoredSub = roundTrip.extension.value(
            QStringLiteral("rx1SubSlice")).toObject();
        check(restoredSub.value(QStringLiteral("enabled")).toBool()
              && restoredSub.value(QStringLiteral("frequencyHz")).toDouble() == 7'096'000.0
              && restoredSub.value(QStringLiteral("mode")).toString() == QLatin1String("LSB")
              && restoredSub.value(QStringLiteral("audioPan")).toInt() == 68,
              "restores RX1-B existence, tuning, DSP, and audio state");
        const QJsonObject tx40 = roundTrip.extension.value(
            QStringLiteral("txSetpoints")).toObject()
            .value(QStringLiteral("bands")).toObject()
            .value(QStringLiteral("40m")).toObject();
        check(tx40.value(QStringLiteral("drivePercent")).toInt() == 17
              && tx40.value(QStringLiteral("tunePercent")).toInt() == 4
              && tx40.value(QStringLiteral("antenna")).toString()
                    == QLatin1String("A3")
              && !tx40.value(QStringLiteral("txCfirEnabled")).toBool(),
              "restores safe SunSDR TX setpoints per band");
        check(!tx40.contains(QStringLiteral("mox"))
              && !tx40.contains(QStringLiteral("tuning"))
              && !tx40.contains(QStringLiteral("transmitting")),
              "never persists active MOX or TUNE state");
        // Phone applet (VOX, delay, AM carrier, +ACC) and the slice lock:
        // the SunSDR has no stage for them, but they must still come back.
        restoredBackend.setVox(true, 37, 64);
        restoredBackend.setAmCarrierLevel(23);
        restoredBackend.setMicAcc(true);
        restoredBackend.setSliceLocked(0, true);
        {
            const RestoredRadioState saved = restoredBackend.currentOperatingState();
            SunSdrBackend reloaded;
            reloaded.applyRestoredState(saved);
            const RestoredRadioState again = reloaded.currentOperatingState();
            const QJsonObject phone = again.extension.value(QStringLiteral("txSetpoints"))
                .toObject().value(QStringLiteral("phone")).toObject();
            check(phone.value(QStringLiteral("voxEnable")).toBool()
                  && phone.value(QStringLiteral("voxLevel")).toInt() == 37
                  && phone.value(QStringLiteral("voxDelay")).toInt() == 64
                  && phone.value(QStringLiteral("amCarrierLevel")).toInt() == 23
                  && phone.value(QStringLiteral("micAcc")).toBool(),
                  "VOX, VOX delay, AM carrier and +ACC survive a save and restore");
            check(again.extension.value(QStringLiteral("sliceLock")).toArray()
                      .at(0).toBool(),
                  "slice lock survives a save and restore");
        }
        restoredBackend.setTunePower(9);
        const QJsonObject tuneOnly = restoredBackend.currentOperatingState()
            .extension.value(QStringLiteral("txSetpoints")).toObject()
            .value(QStringLiteral("bands")).toObject()
            .value(QStringLiteral("40m")).toObject();
        check(tuneOnly.value(QStringLiteral("tunePercent")).toInt() == 9,
              "persists a Tune Power edit without requiring TUNE to key");
        restoredBackend.invokeExtension(QStringLiteral("sunsdr"),
            QStringLiteral("txCfirEnabled"), 0, true);
        const QJsonObject cfirChanged = restoredBackend.currentOperatingState()
            .extension.value(QStringLiteral("txSetpoints")).toObject()
            .value(QStringLiteral("bands")).toObject()
            .value(QStringLiteral("40m")).toObject();
        check(cfirChanged.value(QStringLiteral("txCfirEnabled")).toBool(),
              "persists the SunSDR TX CFIR preference per band");
    }
    {
        SunSdrBackend restoredAnf;
        RestoredRadioState state;
        state.extension.insert(QStringLiteral("rxDsp"), QJsonObject{
            {QStringLiteral("autoNotchBands"), QJsonArray{
                QJsonObject{{QStringLiteral("40m"), true}, {QStringLiteral("20m"), false},
                            {QStringLiteral("bad"), QStringLiteral("true")}},
                QJsonObject{{QStringLiteral("20m"), true}},
                QJsonObject{}, QJsonObject{{QStringLiteral("40m"), true}}}}});
        restoredAnf.applyRestoredState(state);
        const QJsonArray saved = restoredAnf.currentOperatingState().extension
            .value(QStringLiteral("rxDsp")).toObject()
            .value(QStringLiteral("autoNotchBands")).toArray();
        check(saved.size() == 4 && saved[0].toObject().value("40m").toBool()
              && !saved[0].toObject().contains("bad") && saved[3].toObject().value("40m").toBool(),
              "ANF restores four independent band maps and rejects non-boolean values");
        {
            // Manual notches are remembered with the radio: a valid record
            // round-trips with its width clamped to the DSP's bounds, and a
            // record with no usable centre is dropped rather than notching
            // somewhere surprising.
            SunSdrBackend restoredTnf;
            RestoredRadioState tnfState;
            tnfState.extension.insert(QStringLiteral("rxDsp"), QJsonObject{
                {QStringLiteral("notches"), QJsonArray{
                    QJsonObject{{QStringLiteral("centerHz"), 7'074'500.0},
                                {QStringLiteral("widthHz"), 9000.0},
                                {QStringLiteral("active"), false}},
                    QJsonObject{{QStringLiteral("centerHz"), 0.0},
                                {QStringLiteral("widthHz"), 100.0}},
                    QJsonObject{{QStringLiteral("centerHz"), 14'100'000.0},
                                {QStringLiteral("widthHz"), 10.0}}}}});
            restoredTnf.applyRestoredState(tnfState);
            const QJsonArray notches = restoredTnf.currentOperatingState().extension
                .value(QStringLiteral("rxDsp")).toObject()
                .value(QStringLiteral("notches")).toArray();
            check(notches.size() == 2
                      && notches[0].toObject().value("centerHz").toDouble() == 7'074'500.0
                      && notches[0].toObject().value("widthHz").toDouble() == 6000.0
                      && !notches[0].toObject().value("active").toBool(true)
                      && notches[1].toObject().value("widthHz").toDouble()
                             == hl2::Hl2RxDsp::kMinNotchWidthHz
                      && notches[1].toObject().value("active").toBool(false),
                  "TNF restores the remembered notches, clamps widths and drops a centreless record");
        }
        {
            SunSdrBackend restoredNr;
            RestoredRadioState nrState;
            nrState.extension.insert(QStringLiteral("rxDsp"), QJsonObject{
                {QStringLiteral("noiseReduction"), QJsonArray{
                    QJsonObject{{QStringLiteral("on"), true}, {QStringLiteral("level"), 70}},
                    QJsonObject{{QStringLiteral("on"), false}, {QStringLiteral("level"), 30}}}},
                {QStringLiteral("noiseBlanker"), QJsonArray{
                    QJsonObject{{QStringLiteral("on"), true}, {QStringLiteral("level"), 73}},
                    QJsonObject{{QStringLiteral("on"), false}, {QStringLiteral("level"), 20}},
                    QJsonObject{{QStringLiteral("on"), true}, {QStringLiteral("level"), 85}},
                    QJsonObject{{QStringLiteral("on"), true}, {QStringLiteral("level"), 140}}}},
                {QStringLiteral("nnrModel"), 1},
                {QStringLiteral("noiseStagesAfterAgc"), true}});
            restoredNr.applyRestoredState(nrState);
            const QJsonObject rxDsp = restoredNr.currentOperatingState().extension
                .value(QStringLiteral("rxDsp")).toObject();
            const QJsonArray nr = rxDsp.value(QStringLiteral("noiseReduction")).toArray();
            const QJsonArray nb = rxDsp.value(QStringLiteral("noiseBlanker")).toArray();
            check(nb.size() == 4 && nb[0].toObject().value("on").toBool()
                      && nb[0].toObject().value("level").toInt() == 73
                      && !nb[1].toObject().value("on").toBool()
                      && nb[2].toObject().value("on").toBool()
                      && nb[3].toObject().value("level").toInt() == 100,
                  "NB restores four independent slices and bounds the level");
            check(nr.size() == 4 && nr[0].toObject().value("on").toBool()
                      && nr[0].toObject().value("level").toInt() == 70
                      && !nr[1].toObject().value("on").toBool()
                      && nr[1].toObject().value("level").toInt() == 30
                      && !nr[2].toObject().value("on").toBool()
                      && rxDsp.value(QStringLiteral("nnrModel")).toInt() == 1
                      && rxDsp.value(QStringLiteral("noiseStagesAfterAgc")).toBool(),
                  "NNR restores per-slice enable/level plus the radio-level model and placement");
        }
        {
            SunSdrBackend restoredSql;
            RestoredRadioState sqlState;
            sqlState.extension.insert(QStringLiteral("rxDsp"), QJsonObject{
                {QStringLiteral("squelchBands"), QJsonArray{
                    QJsonObject{{QStringLiteral("2m"), QJsonObject{{QStringLiteral("on"), true},
                                                                  {QStringLiteral("level"), 45}}},
                                {QStringLiteral("40m"), QJsonObject{{QStringLiteral("on"), false},
                                                                   {QStringLiteral("level"), 140}}},
                                {QStringLiteral("bad"), true},
                                {QStringLiteral("worse"), QJsonObject{{QStringLiteral("on"), 1}}}},
                    QJsonObject{}, QJsonObject{},
                    QJsonObject{{QStringLiteral("20m"), QJsonObject{{QStringLiteral("on"), true},
                                                                   {QStringLiteral("level"), 30}}}}}}});
            restoredSql.applyRestoredState(sqlState);
            const QJsonArray saved = restoredSql.currentOperatingState().extension
                .value(QStringLiteral("rxDsp")).toObject()
                .value(QStringLiteral("squelchBands")).toArray();
            check(saved.size() == 4
                      && saved[0].toObject().value("2m").toObject().value("on").toBool()
                      && saved[0].toObject().value("2m").toObject().value("level").toInt() == 45
                      && !saved[0].toObject().value("40m").toObject().value("on").toBool()
                      && saved[0].toObject().value("40m").toObject().value("level").toInt() == 100
                      && !saved[0].toObject().contains("bad")
                      && !saved[0].toObject().contains("worse")
                      && saved[3].toObject().value("20m").toObject().value("level").toInt() == 30,
                  "squelch restores four independent per-band maps, bounds the level and rejects malformed entries");
            restoredSql.applyRestoredState({});
            const QJsonArray clearedSql = restoredSql.currentOperatingState().extension
                .value(QStringLiteral("rxDsp")).toObject().value(QStringLiteral("squelchBands")).toArray();
            check(clearedSql.size() == 4 && clearedSql[0].toObject().isEmpty()
                      && clearedSql[3].toObject().isEmpty(),
                  "empty restore clears squelch preferences when changing radios");
        }
        restoredAnf.applyRestoredState({});
        const QJsonArray cleared = restoredAnf.currentOperatingState().extension
            .value(QStringLiteral("rxDsp")).toObject().value(QStringLiteral("autoNotchBands")).toArray();
        check(cleared[0].toObject().isEmpty() && cleared[3].toObject().isEmpty(),
              "empty restore clears ANF preferences when changing radios");
    }
    FakeRadio radio;
    SunSdrBackend backend;
    bool connected = false;
    bool failed = false;
    int slices = 0;
    bool subSlicePublished = false;
    bool subSliceRemoved = false;
    int observedTxSlice = 0;
    int panStates = 0;
    int levelDefinitions = 0;
    int forwardDefinitions = 0;
    int subLevelDefinitions = 0;
    double forwardWatts = -1.0;
    double subLevelDbm = -200.0;
    double panCenterMhz = 0.0;
    double panWidthMhz = 0.0;
    int notchChangedCount = 0;
    int notchRemovedCount = 0;
    int lastNotchId = -1;
    NotchDelta lastNotch;
    int spectrumFrames = 0;
    int rx2SpectrumFrames = 0;
    bool rx2SlicePublished = false;
    bool rx2SubSlicePublished = false;
    bool rx2SubSliceRemoved = false;
    bool rx2PanRemoved = false;
    int waterfallRows = 0;
    double lastWaterfallCenterMhz = 0.0;
    double lastWaterfallBandwidthMhz = 0.0;
    QByteArray lastSpectrumFrame;
    QObject::connect(&backend, &IRadioBackend::connected, [&]() { connected = true; });
    QObject::connect(&backend, &IRadioBackend::connectionError,
                     [&](const QString& error) {
                         std::fprintf(stderr, "backend error: %s\n", qPrintable(error));
                         failed = true;
                     });
    QObject::connect(&backend, &IRadioBackend::sliceChanged,
                     [&](int id, const SliceDelta& delta) {
                         ++slices;
                         if (id == 1 && delta.letter == QStringLiteral("B")
                             && delta.txSlice == false) {
                             subSlicePublished = true;
                         }
                        if (id == 2 && delta.panId == QStringLiteral("0xe1000001")
                             && delta.letter == QStringLiteral("A")) {
                            rx2SlicePublished = true;
                        }
                        if (id == 3 && delta.panId == QStringLiteral("0xe1000001")
                            && delta.letter == QStringLiteral("B")) {
                            rx2SubSlicePublished = true;
                        }
                         if (delta.txSlice == true) observedTxSlice = id;
                     });
    QObject::connect(&backend, &IRadioBackend::sliceRemoved, [&](int id) {
        if (id == 1) subSliceRemoved = true;
        if (id == 3) rx2SubSliceRemoved = true;
    });
    QObject::connect(&backend, &IRadioBackend::panCenterBandwidthChanged,
                     [&](const QString&, double center, double width) {
                         ++panStates;
                         panCenterMhz = center;
                         panWidthMhz = width;
                     });
    QObject::connect(&backend, &IRadioBackend::spectrumFrameReady,
                     [&](int panIndex, const QByteArray& frame) {
                         ++spectrumFrames;
                         if (panIndex == 1) ++rx2SpectrumFrames;
                         lastSpectrumFrame = frame;
                     });
    QObject::connect(&backend, &IRadioBackend::panRemoved,
                     [&](const QString& panId) {
                         rx2PanRemoved = panId == QLatin1String("0xe1000001");
                     });
    QObject::connect(&backend, &IRadioBackend::waterfallRowReady,
                     [&](int panId, const QByteArray&) {
                         ++waterfallRows;
                         lastWaterfallCenterMhz = backend.property(
                             qPrintable(QStringLiteral("waterfallFrameCenterMhz.%1")
                                            .arg(panId))).toDouble();
                         lastWaterfallBandwidthMhz = backend.property(
                             qPrintable(QStringLiteral("waterfallFrameBandwidthMhz.%1")
                                            .arg(panId))).toDouble();
                     });
    QObject::connect(&backend, &IRadioBackend::meterDefined,
                     [&](const MeterDef& def) {
                        if (def.source == QLatin1String("SLC")
                             && def.name == QLatin1String("LEVEL")
                             && def.unit == QLatin1String("dBm")
                             && def.sourceIndex == 0)
                            ++levelDefinitions;
                        if (def.source == QLatin1String("SLC")
                            && def.name == QLatin1String("LEVEL")
                            && def.unit == QLatin1String("dBm")
                            && def.sourceIndex == 1)
                            ++subLevelDefinitions;
                         if (def.source == QLatin1String("TX")
                             && def.name == QLatin1String("FWDPWR")
                             && def.unit == QLatin1String("Watts")) {
                             ++forwardDefinitions;
                         }
                     });
    QObject::connect(&backend, &IRadioBackend::meterUpdate,
                     [&](const QString& name, double value) {
        if (name == QLatin1String("TX:FWDPWR")) {
            forwardWatts = value;
        } else if (name == QLatin1String("SLC1:LEVEL")) {
            subLevelDbm = value;
        }
    });
    QObject::connect(&backend, &IRadioBackend::notchChanged,
                     [&](int id, const NotchDelta& delta) {
        ++notchChangedCount;
        lastNotchId = id;
        lastNotch = delta;
    });
    QObject::connect(&backend, &IRadioBackend::notchRemoved,
                     [&](int) { ++notchRemovedCount; });

    RadioConnectRequest request;
    request.host = QStringLiteral("127.0.0.1");
    request.port = radio.control.localPort();
    QUdpSocket portProbe;
    check(portProbe.bind(QHostAddress::LocalHost, 0), "reserves a loopback IQ test port");
    const quint16 iqLocalPort = portProbe.localPort();
    portProbe.close();
    request.params.insert(QStringLiteral("sunsdr.streamLocalPort"), iqLocalPort);
    request.params.insert(QStringLiteral("sunsdr.streamSourcePort"), radio.stream.localPort());
    backend.connectRadio(request);
    // Start is confirmed by validated IQ rather than a control reply. The fake
    // reply is deliberately irrelevant to the backend lifecycle.
    check(spinUntil([&]() { return radio.commands.size() >= 1; }),
          "emits one start command");
    radio.stream.writeDatagram(iqFrame(1), QHostAddress::LocalHost, iqLocalPort);
    check(spinUntil([&]() { return failed || (connected && radio.commands.size() >= 7); })
          && !failed, "connects, starts IQ, and completes primary/companion RX tune");
    check(radio.commands.mid(0, 7) == QList<int>{1, 9, 8, 5, 0x1e, 0x15, 0x18},
          "uses safe startup order, applies front end, and selects ANT1");
    check(frequencyTenths(radio.datagrams.at(1)) == 141'075'000ULL
          && frequencyTenths(radio.datagrams.at(2)) == 142'000'000ULL,
          "sends 14.1075 MHz analog LO and 14.2 MHz displayed COMP center");
    check(std::abs(panCenterMhz - 14.2) < 1.0e-9
          && std::abs(panWidthMhz - 0.3125) < 1.0e-9,
          "reports the COMP center and full native 312.5 kHz spectrum span");
    check(static_cast<unsigned char>(radio.datagrams.at(3).at(18)) == 0x82,
          "starts the physical front end at 0 dB bypass (0x82)");
    check(static_cast<unsigned char>(radio.datagrams.at(4).at(18)) == 0
          && static_cast<unsigned char>(radio.datagrams.at(5).at(18)) == 0x01,
          "uses exact Artemis HF ANT1 preamble and selector");
    // A zero-IQ FFT is -240 dB in Hl2Spectrum's finite log floor. Verify
    // that the real RX publication path applies the advertised conversion,
    // rather than only testing a standalone conversion helper.
    for (quint16 seq = 2; seq < 75; ++seq) {
        radio.stream.writeDatagram(iqFrame(seq), QHostAddress::LocalHost, iqLocalPort);
        if (seq % 8 == 0) { spinUntil([] { return false; }, 10); }
    }
    check(spinUntil([&] { return !lastSpectrumFrame.isEmpty(); }, 1000),
          "RX spectrum publishes before any TX request");
    if (!lastSpectrumFrame.isEmpty()) {
        float firstBin = 0.0f;
        std::memcpy(&firstBin, lastSpectrumFrame.constData(), sizeof(firstBin));
        const double shift = backend.capabilities().extensions.value(
            QStringLiteral("spectrum.displayShiftDb")).toDouble();
        check(std::abs(firstBin - (-240.0 + shift)) < 0.001,
              "published RX spectrum uses calibrated density, not raw FFT values");
    }
    check(backend.capabilities().canTransmit
              && backend.capabilities().hostModulates
              && backend.capabilities().takesTxAudioOverSeam
              && backend.capabilities().hasTxFilterControls,
          "TX4 build exposes host-modulated audio and TX passband controls");
    check(backend.capabilities().maxSlices == 4
              && backend.capabilities().maxPanadapters == 2,
          "advertises two physical receivers with two SubRX slices each");
    check(backend.capabilities().receiveOnlyModes.contains(QStringLiteral("WFM")),
          "declares broadcast WFM receive-only");
    check(backend.capabilities().maxNotchFilters == 1024
              && !backend.capabilities().notchHasDepth
              && backend.capabilities().notchMinWidthHz
                    == hl2::Hl2RxDsp::kMinNotchWidthHz,
          "advertises host-WDSP TNF capability and its real width floor");
    check(backend.capabilities().hasHostAutoNotch && !backend.capabilities().hasRadioSideDsp,
          "SunSDR exposes host ANF without claiming unrelated firmware DSP");
    std::array<bool, 4> anfStates{};
    QObject::connect(&backend, &IRadioBackend::sliceChanged,
                     [&](int id, const SliceDelta& delta) {
        if (id >= 0 && id < 4 && delta.anf.has_value()) {
            anfStates[id] = *delta.anf;
        }
    });
    check(backend.capabilities().hasHostNoiseBlanker, "SunSDR advertises host NB");
    {
        bool nbState = false;
        int nbLevel = -1;
        const auto nbConnection = QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& delta) {
                if (id == 0 && delta.nb) { nbState = *delta.nb; }
                if (id == 0 && delta.nbLevel) { nbLevel = *delta.nbLevel; }
            });
        const int beforeNb = radio.commands.size();
        backend.setSliceNoiseBlanker(0, true, 73);
        check(backend.appliedNoiseBlanker(0) && nbState && nbLevel == 73
                  && !backend.appliedNoiseBlanker(1) && radio.commands.size() == beforeNb,
              "NB engages only the addressed receive DSP without a radio command");
        backend.setSliceNoiseBlanker(0, false, 73);
        check(!backend.appliedNoiseBlanker(0) && !nbState, "NB disengages");
        QObject::disconnect(nbConnection);
    }
    const int beforeAnf = radio.commands.size();
    backend.setSliceAutoNotch(0, true);
    check(backend.appliedAutoNotch(0) && anfStates[0]
          && !backend.appliedAutoNotch(1) && radio.commands.size() == beforeAnf,
          "ANF engages only the addressed WDSP slice without a radio command");
    {
        std::array<bool, 4> sqlStates{};
        std::array<int, 4> sqlLevels{};
        const QMetaObject::Connection sqlConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
                         [&](int id, const SliceDelta& delta) {
            if (id >= 0 && id < 4 && delta.squelchOn.has_value()) {
                sqlStates[id] = *delta.squelchOn;
                if (delta.squelchLevel.has_value()) sqlLevels[id] = *delta.squelchLevel;
            }
        });
        const int beforeSql = radio.commands.size();
        backend.setSliceSquelch(0, true, 42);
        check(backend.appliedSquelch(0) && backend.appliedSquelchLevel(0) == 42
              && sqlStates[0] && sqlLevels[0] == 42
              && !backend.appliedSquelch(1) && radio.commands.size() == beforeSql,
              "squelch engages only the addressed WDSP slice without a radio command");
        backend.setSliceSquelch(0, true, 250);
        check(backend.appliedSquelchLevel(0) == 100 && sqlLevels[0] == 100,
              "squelch bounds the level to the seam's 0..100");
        backend.setSliceSquelch(-1, true, 50);
        backend.setSliceSquelch(4, true, 50);
        backend.setSliceSquelch(3, true, 50);
        check(!backend.appliedSquelch(3), "invalid or absent slices cannot enable the squelch");
        backend.setSliceSquelch(0, false, 42);
        check(!backend.appliedSquelch(0) && !sqlStates[0] && sqlLevels[0] == 42,
              "squelch disengages and keeps its threshold");
        QObject::disconnect(sqlConn);
    }
    {
        std::array<bool, 4> nrStates{};
        std::array<int, 4> nrLevels{};
        const QMetaObject::Connection nrConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
                         [&](int id, const SliceDelta& delta) {
            if (id >= 0 && id < 4 && delta.nr.has_value()) {
                nrStates[id] = *delta.nr;
                if (delta.nrLevel.has_value()) nrLevels[id] = *delta.nrLevel;
            }
        });
        const int beforeNr = radio.commands.size();
        backend.setSliceNoiseReduction(0, true, 65);
        check(backend.capabilities().hasHostNoiseReduction
              && backend.appliedNoiseReduction(0) && nrStates[0] && nrLevels[0] == 65
              && !backend.appliedNoiseReduction(1) && radio.commands.size() == beforeNr,
              "NNR engages only the addressed WDSP slice without a radio command");
        backend.setSliceNoiseReduction(0, false, 65);
        check(!backend.appliedNoiseReduction(0) && !nrStates[0], "NNR disengages");
        QObject::disconnect(nrConn);
    }
    for (const QString& mode : {QStringLiteral("CWL"), QStringLiteral("CWU"),
                               QStringLiteral("DIGU"), QStringLiteral("DIGL"),
                               QStringLiteral("NFM"), QStringLiteral("WFM")}) {
        backend.setSliceMode(0, mode);
        backend.setSliceAutoNotch(0, true);
        check(!backend.appliedAutoNotch(0) && !anfStates[0],
              "CW/digital/FM modes bypass ANF even on an explicit enable request");
    }
    backend.setSliceMode(0, QStringLiteral("USB"));
    check(backend.appliedAutoNotch(0) && anfStates[0],
          "returning to voice restores the remembered ANF preference");
    backend.setSliceAutoNotch(-1, true);
    backend.setSliceAutoNotch(4, true);
    backend.setSliceAutoNotch(3, true);
    check(!backend.appliedAutoNotch(3), "invalid or absent slices cannot enable ANF");
    backend.createNotch(14'201'500.0, 10.0);
    check(notchChangedCount == 1 && lastNotchId > 0
              && lastNotch.centerHz == 14'201'500.0
              && lastNotch.widthHz == hl2::Hl2RxDsp::kMinNotchWidthHz,
          "creates a SunSDR TNF and reports the WDSP-clamped geometry");
    const int firstNotchId = lastNotchId;
    NotchDelta movedNotch;
    movedNotch.centerHz = 14'202'000.0;
    movedNotch.widthHz = 700.0;
    backend.setNotch(firstNotchId, movedNotch);
    check(notchChangedCount == 2 && lastNotchId == firstNotchId
              && lastNotch.centerHz == 14'202'000.0
              && lastNotch.widthHz == 700.0,
          "moves and resizes a SunSDR TNF without changing its stable id");
    backend.setNotchesEnabled(false);
    backend.setNotchesEnabled(true);
    backend.removeNotch(firstNotchId);
    check(notchRemovedCount == 1,
          "globally bypasses and removes the SunSDR TNF through the backend seam");
    const int beforeRx2Create = radio.commands.size();
    check(backend.createPanadapter()
              && spinUntil([&]() { return rx2SlicePublished; }),
          "creates RX2-A through the backend panadapter lifecycle seam");
    check(spinUntil([&]() { return radio.commands.size() >= beforeRx2Create + 29; })
              && radio.commands.at(beforeRx2Create) == 0x02
              && radio.commands.at(beforeRx2Create + 6) == 0x1b
              && radio.commands.at(beforeRx2Create + 28) == 0x22,
          "executes the complete 29-command Artemis RX2 activation topology");
    for (quint16 sequence = 1; sequence < 55; ++sequence) {
        radio.stream.writeDatagram(iqFrame(sequence, 1), QHostAddress::LocalHost,
                                   iqLocalPort);
    }
    check(spinUntil([&]() { return rx2SpectrumFrames > 0; }),
          "routes receiver-1 IQ exclusively to panadapter 2");
    const int beforeRx2CpanTune = radio.commands.size();
    backend.setSliceFrequency(2, 14'220'000.0);
    check(radio.commands.size() == beforeRx2CpanTune
              && std::abs(backend.appliedRx2DspShiftHz() - 20'000.0) < 1.0,
          "RX2 CPAN tunes in-span through WDSP without moving COMP[1]");
    backend.setSliceAutoNotch(2, true);
    check(backend.appliedAutoNotch(2) && backend.appliedAutoNotch(0)
          && !backend.appliedAutoNotch(3), "RX2-A has an independent ANF");
    check(backend.createSlice(QStringLiteral("0xe1000001"), 14'240'000.0)
              && rx2SubSlicePublished,
          "creates RX2-B on receiver 2's shared IQ capture");
    const int beforeRx2SubTune = radio.commands.size();
    backend.setSliceFrequency(3, 14'250'000.0);
    check(radio.commands.size() == beforeRx2SubTune
              && std::abs(backend.appliedRx2SubDspShiftHz() - 50'000.0) < 1.0,
          "tunes RX2-B independently without moving COMP[1]");
    backend.setSliceAutoNotch(3, true);
    backend.setSliceAutoNotch(2, false);
    check(backend.appliedAutoNotch(3) && !backend.appliedAutoNotch(2)
          && backend.appliedAutoNotch(0), "RX2-B ANF is independent of RX2-A and RX1");
    check(!backend.createSlice(QStringLiteral("0xe1000001"), 14'260'000.0),
          "enforces the two-slice RX2 limit");
    const QJsonObject rx2State = backend.currentOperatingState().extension
        .value(QStringLiteral("rx2")).toObject();
    check(rx2State.value(QStringLiteral("subSlice")).toObject()
              .value(QStringLiteral("enabled")).toBool(),
          "persists RX2-B existence and receive state");
    backend.setTxSlice(3);
    check(observedTxSlice == 3, "moves transmit ownership to RX2-B");
    check(backend.removeSlice(3) && rx2SubSliceRemoved,
          "removes RX2-B through the backend lifecycle seam");
    check(observedTxSlice == 2,
          "returns transmit ownership to RX2-A when RX2-B is removed");
    const int beforeRx2Remove = radio.commands.size();
    check(backend.removePanadapter(QStringLiteral("0xe1000001"))
              && spinUntil([&]() { return rx2PanRemoved; }),
          "removes RX2 through the backend lifecycle seam");
    check(spinUntil([&]() { return radio.commands.size() >= beforeRx2Remove + 29; })
              && static_cast<unsigned char>(
                     radio.datagrams.at(beforeRx2Remove + 6).at(18)) == 0,
          "executes the complete RX2 disable topology");
    check(backend.createSlice(QStringLiteral("0xe1000000"), 14'220'000.0)
              && subSlicePublished,
          "creates RX1-B on the shared IQ capture and keeps TX on RX1-A");
    for (quint16 sequence = 2; sequence < 30; ++sequence) {
        radio.stream.writeDatagram(iqFrame(sequence), QHostAddress::LocalHost,
                                   iqLocalPort);
    }
    check(spinUntil([&]() { return subLevelDbm > -200.0; })
              && subLevelDefinitions == 1,
          "publishes an independently addressed RX1-B S-meter");
    backend.setSliceAutoNotch(1, true);
    backend.setSliceAutoNotch(0, false);
    check(backend.appliedAutoNotch(1) && !backend.appliedAutoNotch(0),
          "RX1-B ANF is independent of RX1-A");
    backend.setSliceAutoNotch(0, true);
    const RestoredRadioState withSubSlice = backend.currentOperatingState();
    check(withSubSlice.extension.value(QStringLiteral("rx1SubSlice"))
              .toObject().value(QStringLiteral("enabled")).toBool(),
          "persists RX1-B existence and receive state");
    const int beforeSubTune = radio.commands.size();
    backend.setSliceFrequency(1, 14'230'000.0);
    check(radio.commands.size() == beforeSubTune,
          "tunes RX1-B independently without moving the physical receiver");
    check(!backend.createSlice(QStringLiteral("0xe1000000"), 14'240'000.0),
          "enforces the two-slice receiver limit");
    backend.setTxSlice(1);
    check(observedTxSlice == 1,
          "moves transmit ownership from RX1-A to RX1-B");
    check(backend.removeSlice(1) && subSliceRemoved,
          "removes RX1-B through the backend lifecycle seam");
    check(!backend.currentOperatingState().extension.value(
              QStringLiteral("rx1SubSlice")).toObject()
              .value(QStringLiteral("enabled")).toBool(true),
          "persists RX1-B removal");
    check(observedTxSlice == 0,
          "returns TX ownership to RX1-A when RX1-B is removed");
    check(slices >= 2 && panStates >= 2,
          "publishes initial state and the emitted RX tune");
    check(levelDefinitions == 1,
          "defines the slice LEVEL meter consumed by Aether's S-meter");
    QByteArray powerTelemetry(34, 0);
    powerTelemetry[0] = 0x32; powerTelemetry[1] = static_cast<char>(0xff);
    powerTelemetry[2] = 0x00; powerTelemetry[3] = 0x1f;
    powerTelemetry[14] = 85;
    radio.stream.writeDatagram(powerTelemetry, QHostAddress::LocalHost, iqLocalPort);
    check(spinUntil([&]() { return forwardWatts >= 0.0; })
              && forwardDefinitions == 1
              && std::abs(forwardWatts - 11.14048) < 0.001,
          "routes recurring 0x1f/00 telemetry into Aether's Watts power meter");

    const int beforeCpanTune = radio.commands.size();
    backend.setSliceFrequency(0, 14'225'000.0);
    check(radio.commands.size() == beforeCpanTune,
          "CPAN in-span tune does not move the physical SunSDR IQ center");
    check(std::abs(panCenterMhz - 14.2) < 1.0e-9
          && std::abs(backend.appliedDspShiftHz() - 25'000.0) < 0.5,
          "CPAN keeps the panafall at 14.2 MHz and shifts WDSP to the selected receiver");

    // The panafall caches 312.5 kHz, but WDSP receives a 192 kHz resampled IQ
    // stream. A VFO 90 kHz from centre is visible yet leaves insufficient room
    // for the widest RX passband, so it must move the hardware centre instead
    // of silently producing no audio until the operator pans.
    const int beforeDspEdgeTune = radio.commands.size();
    backend.setSliceFrequency(0, 14'290'000.0);
    check(spinUntil([&]() { return radio.commands.size() >= beforeDspEdgeTune + 2; }),
          "recenters hardware before a visible VFO leaves the audio DSP passband");
    check(std::abs(panCenterMhz - 14.290) < 1.0e-9
          && std::abs(backend.appliedDspShiftHz()) < 0.5,
          "keeps the recentered edge signal inside WDSP instead of rendering silent");
    const int beforeReturnToCenter = radio.commands.size();
    backend.setSliceFrequency(0, 14'200'000.0);
    check(spinUntil([&]() {
              return radio.commands.size() >= beforeReturnToCenter + 2;
          }),
          "completes the return-to-centre tune before later assertions");

    const QList<QPair<QString, WdspChannel::Mode>> receiveModes{
        {QStringLiteral("USB"), WdspChannel::Mode::Usb},
        {QStringLiteral("LSB"), WdspChannel::Mode::Lsb},
        {QStringLiteral("DSB"), WdspChannel::Mode::Dsb},
        {QStringLiteral("AM"), WdspChannel::Mode::Am},
        {QStringLiteral("SAM"), WdspChannel::Mode::Sam},
        {QStringLiteral("CW"), WdspChannel::Mode::Cwu},
        {QStringLiteral("CWL"), WdspChannel::Mode::Cwl},
        {QStringLiteral("CWU"), WdspChannel::Mode::Cwu},
        {QStringLiteral("FM"), WdspChannel::Mode::Fm},
        {QStringLiteral("NFM"), WdspChannel::Mode::Fm},
        {QStringLiteral("WFM"), WdspChannel::Mode::Wbfm},
        {QStringLiteral("DIGU"), WdspChannel::Mode::Digu},
        {QStringLiteral("DIGL"), WdspChannel::Mode::Digl},
    };
    bool allModesApplied = true;
    for (const auto& [name, expected] : receiveModes) {
        backend.setSliceMode(0, name);
        allModesApplied = allModesApplied
            && spinUntil([&]() { return backend.appliedDspMode() == expected; }, 250);
    }
    check(allModesApplied, "applies every advertised receive mode to WDSP");

    backend.setSliceMode(0, QStringLiteral("WFM"));
    RestoredRadioState wfmState = backend.currentOperatingState();
    check(wfmState.filterLowHz == -80'000 && wfmState.filterHighHz == 80'000,
          "WFM starts with a broadcast-width 160 kHz passband");
    check(backend.appliedDspSampleRateHz() == 192'000,
          "WFM discriminator runs before the 48 kHz narrow-mode decimator");
    backend.setSliceFilter(0, -90'000, 90'000);
    wfmState = backend.currentOperatingState();
    check(wfmState.filterLowHz == -90'000 && wfmState.filterHighHz == 90'000,
          "WFM accepts the widest safe 180 kHz filter");

    backend.setSliceMode(0, QStringLiteral("LSB"));
    check(backend.appliedDspSampleRateHz()
              == hl2::Hl2RxDsp::kWdspDspSampleRateHz,
          "leaving WFM restores the established 48 kHz narrow-mode DSP rate");
    backend.setSliceFilter(0, -3648, 164);
    backend.setSliceMode(0, QStringLiteral("AM"));
    const RestoredRadioState amState = backend.currentOperatingState();
    check(amState.filterLowHz == -3000 && amState.filterHighHz == 3000,
          "AM transition converts an almost-one-sided LSB filter to the symmetric 6 kHz preset");

    backend.setSliceMode(0, QStringLiteral("SAM"));
    const RestoredRadioState samState = backend.currentOperatingState();
    check(samState.filterLowHz == -3000 && samState.filterHighHz == 3000,
          "SAM transition retains a symmetric carrier-centred passband");

    backend.setSliceMode(0, QStringLiteral("LSB"));
    const RestoredRadioState lsbAfterAm = backend.currentOperatingState();
    check(lsbAfterAm.filterLowHz == -2900 && lsbAfterAm.filterHighHz == -100,
          "leaving AM for LSB restores a lower-sideband-only passband");
    backend.setSliceMode(0, QStringLiteral("USB"));
    const RestoredRadioState usbAfterLsb = backend.currentOperatingState();
    check(usbAfterLsb.filterLowHz == 100 && usbAfterLsb.filterHighHz == 2900,
          "switching to USB restores an upper-sideband-only passband");
    backend.setSliceMode(0, QStringLiteral("CW"));
    const RestoredRadioState cwState = backend.currentOperatingState();
    check(cwState.filterLowHz == -250 && cwState.filterHighHz == 250,
          "switching to CW restores its narrow carrier-centred passband");

    backend.setSliceMode(0, QStringLiteral("NFM"));
    const int before2mTune = radio.commands.size();
    backend.setSliceFrequency(0, 144'200'000.0);
    check(spinUntil([&]() { return radio.commands.size() >= before2mTune + 8; }),
          "enters the native 2 m receive path before tuning");
    check(radio.commands.mid(before2mTune, 8)
              == QList<int>{0x1e, 0x15, 0x22, 0x18, 0x20, 0x18, 0x09, 0x08}
          && static_cast<unsigned char>(radio.datagrams.at(before2mTune + 2).at(22)) == 0x8c
          && static_cast<unsigned char>(radio.datagrams.at(before2mTune + 2).at(23)) == 0x86
          && static_cast<unsigned char>(radio.datagrams.at(before2mTune + 2).at(24)) == 0x47
          && static_cast<unsigned char>(radio.datagrams.at(before2mTune + 4).at(18)) == 0x01
          && static_cast<unsigned char>(radio.datagrams.at(before2mTune + 4).at(22)) == 0x00,
          "uses exact Artemis 2 m xport order and narrow-FM RX config");
    check(frequencyTenths(radio.datagrams.at(before2mTune + 6)) == 1'441'075'000ULL
          && frequencyTenths(radio.datagrams.at(before2mTune + 7)) == 1'442'000'000ULL,
          "uses the proven 92.5 kHz 2 m RX offset and displayed COMP center");

    const int beforeVhfAntenna = radio.commands.size();
    backend.setSliceRxAntenna(0, QStringLiteral("ANT2"));
    check(spinUntil([&]() { return radio.commands.size() >= beforeVhfAntenna + 3; })
          && static_cast<unsigned char>(radio.datagrams.at(beforeVhfAntenna).at(18)) == 0x01
          && static_cast<unsigned char>(radio.datagrams.at(beforeVhfAntenna + 1).at(18)) == 0x01,
          "maps VHF ANT2 to the direct ADC selector without using HF A3");
    const int beforeUnsafeVhfTune = radio.commands.size();
    backend.setTune(true, 1);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    check(radio.commands.size() == beforeUnsafeVhfTune,
          "refuses 2 m TX while the direct ADC/DAC bypass is selected");
    backend.setSliceRxAntenna(0, QStringLiteral("ANT1"));
    spinUntil([&]() { return radio.commands.size() >= beforeVhfAntenna + 6; });

    const int beforeWfmTune = radio.commands.size();
    backend.setSliceFrequency(0, 100'000'000.0);
    check(spinUntil([&]() { return radio.commands.size() >= beforeWfmTune + 2; }),
          "sends broadcast-FM tuning pair");
    const std::uint64_t wfmPrimary = frequencyTenths(
        radio.datagrams.at(beforeWfmTune));
    const std::uint64_t wfmCompanion = frequencyTenths(
        radio.datagrams.at(beforeWfmTune + 1));
    if (wfmPrimary != 1'000'000'000ULL || wfmCompanion != 1'000'000'000ULL) {
        std::printf("WFM frequency payloads: primary=%llu companion=%llu\n",
                    static_cast<unsigned long long>(wfmPrimary),
                    static_cast<unsigned long long>(wfmCompanion));
    }
    check(wfmPrimary == 1'000'000'000ULL
          && wfmCompanion == 1'000'000'000ULL,
          "uses zero analog-LO offset from 80 through 108 MHz");
    check(std::abs(panCenterMhz - 100.0) < 1.0e-9,
          "keeps broadcast-FM display centered on its requested frequency");

    const int beforeHfReturn = radio.commands.size();
    backend.setSliceFrequency(0, 14'200'000.0);
    check(spinUntil([&]() { return radio.commands.size() >= beforeHfReturn + 8; })
          && radio.commands.mid(beforeHfReturn, 8)
              == QList<int>{0x1e, 0x15, 0x22, 0x18, 0x20, 0x18, 0x09, 0x08}
          && static_cast<unsigned char>(radio.datagrams.at(beforeHfReturn + 2).at(22)) == 0x84
          && static_cast<unsigned char>(radio.datagrams.at(beforeHfReturn + 2).at(23)) == 0xd7
          && static_cast<unsigned char>(radio.datagrams.at(beforeHfReturn + 2).at(24)) == 0x17,
          "restores the exact HF receive path before later HF controls");

    const int beforeGain = radio.commands.size();
    backend.setPanAttenuator(QStringLiteral("0xe1000000"), 0);
    backend.setPanAttenuator(QStringLiteral("0xe1000000"), 1);
    backend.setPanAttenuator(QStringLiteral("0xe1000000"), 2);
    backend.setPanAttenuator(QStringLiteral("0xe1000000"), 3);
    check(spinUntil([&]() { return radio.commands.size() >= beforeGain + 4; }),
          "sends all four SunSDR front-end selector states");
    check(static_cast<unsigned char>(radio.datagrams.at(beforeGain + 0).at(18)) == 0x80
          && static_cast<unsigned char>(radio.datagrams.at(beforeGain + 1).at(18)) == 0x81
          && static_cast<unsigned char>(radio.datagrams.at(beforeGain + 2).at(18)) == 0x82
          && static_cast<unsigned char>(radio.datagrams.at(beforeGain + 3).at(18)) == 0x83,
          "maps -20/-10/0/+10 dB to exact wire bytes 0x80/0x81/0x82/0x83");
    const int beforeAntenna = radio.commands.size();
    backend.setSliceRxAntenna(0, QStringLiteral("ANT2"));
    check(spinUntil([&]() { return radio.commands.size() >= beforeAntenna + 3; }),
          "sends the complete HF ANT2 selection transaction");
    check(radio.commands.mid(beforeAntenna, 3) == QList<int>{0x1e, 0x15, 0x18}
          && static_cast<unsigned char>(radio.datagrams.at(beforeAntenna + 1).at(18)) == 0x03,
          "maps HF ANT2 to the exact Artemis selector 0x03");

    backend.setSliceFrequency(0, 7'299'000.0);
    backend.setSliceRxAntenna(0, QStringLiteral("ANT1"));
    check(spinUntil([&]() { return radio.commands.size() >= beforeAntenna + 8; }),
          "prepares the fake TX4 radio at 7.299 MHz on ANT1");
    check(backend.createSlice(QStringLiteral("0xe1000000"), 7'305'000.0),
          "recreates RX1-B for selected-slice TX verification");
    backend.setTxSlice(1);
    const int subTxEntry = radio.commands.size();
    backend.setTune(true, 1);
    check(spinUntil([&]() { return radio.commands.size() >= subTxEntry + 6; }, 1000)
              && frequencyTenths(radio.datagrams.at(subTxEntry)) == 73'050'000ULL,
          "keys TUNE at RX1-B's carrier when TX ownership is on slice B");
    backend.setTune(false);
    check(spinUntil([&]() { return radio.commands.size() >= subTxEntry + 12; }, 1000),
          "restores the shared RX center after RX1-B TUNE");
    backend.setTxSlice(0);
    check(backend.removeSlice(1),
          "returns TX to RX1-A and removes the verification SubRX");
    const int beforeTxIq = radio.streamDatagrams.size();
    backend.setTune(true, 1);
    const int txEntry = radio.commands.size();
    check(spinUntil([&]() {
              return radio.commands.size() >= txEntry + 6
                  && !radio.streamDatagrams.isEmpty();
          }, 1000),
          "TX4 loopback enters and emits IQ");
    check(radio.activeIqBeforeMox == 0,
          "TX4 keeps active-IQ gate closed until after MOX assertion");
    const int activeCommandCount = radio.commands.size();
    check(spinUntil([&]() {
              return radio.streamDatagrams.size() >= beforeTxIq + 40;
          }, 1000)
              && radio.commands.size() == activeCommandCount,
          "TX4 remains active with continuous IQ until explicit release");
    check(spinUntil([&]() {
              return spectrumFrames > 0 && waterfallRows > 0;
          }, 500),
          "TUNE publishes live outgoing-IQ panadapter and waterfall frames");
    check(std::abs(lastWaterfallCenterMhz - panCenterMhz) < 1.0e-9
              && std::abs(lastWaterfallBandwidthMhz - panWidthMhz) < 1.0e-9,
          "TUNE waterfall uses the same per-pan center and span as the panadapter");
    if (!lastSpectrumFrame.isEmpty()) {
        const int count = lastSpectrumFrame.size()
            / static_cast<int>(sizeof(float));
        std::vector<float> bins(static_cast<std::size_t>(count));
        std::memcpy(bins.data(), lastSpectrumFrame.constData(),
                    static_cast<std::size_t>(lastSpectrumFrame.size()));
        const int peak = static_cast<int>(
            std::max_element(bins.cbegin(), bins.cend()) - bins.cbegin());
        check(std::abs(peak - count / 2) <= 1,
              "TUNE TX spectrum places the carrier at the displayed RF center");
    } else {
        check(false, "TUNE TX spectrum supplies a non-empty FFT frame");
    }
    double gapSumMs = 0.0;
    double gapMaximumMs = 0.0;
    for (qsizetype index = 1; index < radio.txArrivalNs.size(); ++index) {
        const double gapMs = (radio.txArrivalNs.at(index)
                              - radio.txArrivalNs.at(index - 1)) / 1.0e6;
        gapSumMs += gapMs;
        gapMaximumMs = std::max(gapMaximumMs, gapMs);
    }
    const double gapAverageMs = radio.txArrivalNs.size() > 1
        ? gapSumMs / static_cast<double>(radio.txArrivalNs.size() - 1) : 0.0;
    std::printf("TX pacer packets=%lld average=%.3f ms maximum=%.3f ms\n",
                static_cast<long long>(radio.txArrivalNs.size()),
                gapAverageMs, gapMaximumMs);
    check(radio.txArrivalNs.size() >= 40
              && gapAverageMs >= 4.8 && gapAverageMs <= 5.5
              && gapMaximumMs < 13.0,
          "TX4 dedicated pacer holds 5.12 ms cadence without UI-timer bursts");
    backend.setTune(false);
    check(spinUntil([&]() { return radio.commands.size() >= txEntry + 12; }, 1000),
          "explicit TUNE release restores RX");
    const QList<int> txExpected{
        0x09, 0x1e, 0x15, 0x20, 0x17, 0x06,
        0x06, 0x20, 0x09, 0x08, 0x1e, 0x15};
    check(radio.commands.mid(txEntry, txExpected.size()) == txExpected,
          "uses exact TX4 entry/explicit-unkey/RX-restoration order");
    check(frequencyTenths(radio.datagrams.at(txEntry)) == 72'990'000ULL,
          "TX4 uses the displayed 7.299 MHz carrier without RX offset");
    check(static_cast<unsigned char>(radio.datagrams.at(txEntry + 2).at(18)) == 0x01
          && static_cast<unsigned char>(radio.datagrams.at(txEntry + 4).at(18)) == 30,
          "TX4 maps ANT1 to A2 and calibrated 40 m 1 percent to raw byte 30");
    check(std::none_of(radio.commands.begin() + txEntry,
                       radio.commands.begin() + txEntry + txExpected.size(),
                       [](int command) { return command == 0x24; }),
          "TX4 suppresses external-PA command for the first test");
    check(std::any_of(radio.streamDatagrams.cbegin(), radio.streamDatagrams.cend(),
                      [](const QByteArray& datagram) {
                          return datagram.size() > 2
                              && static_cast<unsigned char>(datagram.at(2)) == 0xfd;
                      }),
          "TX4 sends SunSDR IQ packets through the existing stream socket");

    constexpr int kMicrophoneFrames = 240; // ten complete 1 kHz cycles at 24 kHz
    QByteArray microphone(kMicrophoneFrames * 4, 0);
    for (int sample = 0; sample < kMicrophoneFrames; ++sample) {
        const double phase = 2.0 * std::numbers::pi * 1000.0
            * static_cast<double>(sample) / 24'000.0;
        const std::int16_t value = static_cast<std::int16_t>(
            std::lround(12'000.0 * std::sin(phase)));
        microphone[sample * 4] = static_cast<char>(value & 0xff);
        microphone[sample * 4 + 1] = static_cast<char>((value >> 8) & 0xff);
        microphone[sample * 4 + 2] = microphone[sample * 4];
        microphone[sample * 4 + 3] = microphone[sample * 4 + 1];
    }
    const QStringList transmitModes{
        QStringLiteral("LSB"), QStringLiteral("USB"),
        QStringLiteral("DSB"), QStringLiteral("AM"),
        QStringLiteral("SAM"), QStringLiteral("CW"),
        QStringLiteral("CWL"), QStringLiteral("CWU"),
        QStringLiteral("FM"), QStringLiteral("NFM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL")};
    bool everyModeKeysAndModulates = true;
    bool digitalSidebandsDisplayOnAir = true;
    for (const QString& mode : transmitModes) {
        backend.setSliceMode(0, mode);
        const int commandStart = radio.commands.size();
        const int iqStart = radio.streamDatagrams.size();
        backend.setKeying(true);
        const bool entered = spinUntil([&]() {
                   return radio.commands.size() >= commandStart + 6;
               }, 1000);
        everyModeKeysAndModulates = everyModeKeysAndModulates && entered;
        const int spectrumStart = spectrumFrames;
        const int waterfallStart = waterfallRows;
        // WDSP TXA and the two resamplers have real startup latency. Feed at
        // microphone cadence instead of bursting into the bounded producer
        // queue; the latter intentionally drops newest packets on saturation.
        for (int block = 0; block < 64; ++block) {
            backend.submitTxAudio(microphone, 24'000, false);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
            QThread::msleep(5);
        }
        const bool paced = spinUntil([&]() {
                   return radio.streamDatagrams.size() >= iqStart + 8;
               }, 1000);
        const bool nonzero = paced && spinUntil([&]() {
            return std::any_of(radio.streamDatagrams.cbegin() + iqStart,
                               radio.streamDatagrams.cend(),
                               [](const QByteArray& datagram) {
                                   return datagram.size() > 10
                                       && std::any_of(datagram.cbegin() + 10,
                                                      datagram.cend(),
                                                      [](char byte) {
                                                          return byte != 0;
                                                      });
                               });
        }, 1000);
        const bool visualized = spinUntil([&]() {
                   return spectrumFrames > spectrumStart
                       && waterfallRows > waterfallStart;
               }, 500);
        if ((mode == QLatin1String("DIGU") || mode == QLatin1String("DIGL"))
            && !lastSpectrumFrame.isEmpty()) {
            const int count = lastSpectrumFrame.size()
                / static_cast<int>(sizeof(float));
            std::vector<float> bins(static_cast<std::size_t>(count));
            std::memcpy(bins.data(), lastSpectrumFrame.constData(),
                        static_cast<std::size_t>(lastSpectrumFrame.size()));
            const int peak = static_cast<int>(
                std::max_element(bins.cbegin(), bins.cend()) - bins.cbegin());
            digitalSidebandsDisplayOnAir = digitalSidebandsDisplayOnAir
                && (mode == QLatin1String("DIGU")
                        ? peak > count / 2
                        : peak < count / 2);
        }
        backend.setKeying(false);
        const bool released = spinUntil([&]() {
                   return radio.commands.size() >= commandStart + 12;
               }, 1000);
        everyModeKeysAndModulates = everyModeKeysAndModulates
            && paced && nonzero && visualized && released;
        if (!(entered && paced && nonzero && visualized && released)) {
            std::fprintf(stderr,
                         "mode %s entered=%d paced=%d nonzero=%d visualized=%d released=%d spectrum=%d->%d waterfall=%d->%d\n",
                         qPrintable(mode), entered, paced, nonzero, visualized,
                         released, spectrumStart, spectrumFrames,
                         waterfallStart, waterfallRows);
        }
    }
    check(everyModeKeysAndModulates,
          "every advertised TX mode keys, converts PC-microphone PCM to non-zero IQ, and restores RX");
    check(digitalSidebandsDisplayOnAir,
          "TX self-spectrum follows on-air Q-first handedness: DIGU above and DIGL below carrier");

    backend.setSliceFrequency(0, 144'200'000.0);
    backend.setSliceMode(0, QStringLiteral("NFM"));
    spinUntil([&]() {
        return radio.commands.size() >= 1
            && radio.commands.constLast() == 0x20;
    });
    const int before2mTx = radio.commands.size();
    backend.setTune(true, 1);
    check(spinUntil([&]() { return radio.commands.size() >= before2mTx + 4; }),
          "offline 2 m TUNE enters through the serialized controller");
    check(radio.commands.mid(before2mTx, 4)
              == QList<int>{0x17, 0x20, 0x06, 0x09}
          && frequencyTenths(radio.datagrams.at(before2mTx + 3))
              == 1'441'990'000ULL,
          "2 m entry primes drive, skips antenna/HF drive entry, and shifts 1 kHz after MOX");
    const int before2mRelease = radio.commands.size();
    backend.setTune(false);
    check(spinUntil([&]() { return radio.commands.size() >= before2mRelease + 5; }),
          "offline 2 m TUNE releases and restores RX");
    check(radio.commands.mid(before2mRelease, 5)
              == QList<int>{0x06, 0x09, 0x20, 0x09, 0x08}
          && frequencyTenths(radio.datagrams.at(before2mRelease + 1))
              == 1'442'000'000ULL
          && frequencyTenths(radio.datagrams.at(before2mRelease + 3))
              == 1'441'075'000ULL
          && frequencyTenths(radio.datagrams.at(before2mRelease + 4))
              == 1'442'000'000ULL,
          "2 m unkey restores the carrier, NFM RX config, and offset RX pair without antenna writes");

    backend.setSliceFrequency(0, 7'299'000.0);
    spinUntil([&]() { return std::abs(panCenterMhz - 7.299) < 1.0e-9; });

    backend.setPanBandwidth(QStringLiteral("0xe1000000"), 78'125.0);
    check(std::abs(panWidthMhz - 0.078125) < 1.0e-9
          && backend.currentOperatingState().sampleRateHz == 78'125,
          "accepts and persists a zoomed 78.125 kHz display span");

    const int beforeRangeZoom = radio.commands.size();
    const double tunedBeforeRangeZoom = backend.currentOperatingState().rfFrequencyHz;
    backend.setPanCenter(QStringLiteral("0xe1000000"), 7'319'000.0,
                         IRadioBackend::PanCenterIntent::Range);
    check(radio.commands.size() == beforeRangeZoom
          && backend.currentOperatingState().rfFrequencyHz == tunedBeforeRangeZoom
          && std::abs(panCenterMhz - 7.319) < 1.0e-9,
          "cursor-anchored range zoom moves the viewport without retuning SunSDR");

    bool disconnected = false;
    QObject::connect(&backend, &IRadioBackend::disconnected,
                     [&]() { disconnected = true; });
    backend.setSliceMode(0, QStringLiteral("USB"));
    backend.setSliceFrequency(0, 14'200'000.0);
    backend.setSliceAutoNotch(0, true);
    backend.setSliceFrequency(0, 7'223'000.0);
    backend.setSliceAutoNotch(0, false);
    backend.setSliceFrequency(0, 14'200'000.0);
    check(backend.appliedAutoNotch(0), "20m recalls its own enabled ANF preference");
    backend.setSliceFrequency(0, 7'223'000.0);
    check(!backend.appliedAutoNotch(0), "40m recalls its own disabled ANF preference");
    {
        // Squelch is remembered per band exactly like ANF: enabled on 2 m FM,
        // it must NOT be on when the slice lands on any HF band, and each HF
        // band keeps its own setting until the operator changes it there.
        std::optional<bool> reportedSql;
        std::optional<int> reportedLevel;
        const QMetaObject::Connection bandSqlConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
                         [&](int id, const SliceDelta& delta) {
            if (id == 0 && delta.squelchOn.has_value()) {
                reportedSql = *delta.squelchOn;
                reportedLevel = delta.squelchLevel;
            }
        });
        backend.setSliceFrequency(0, 145'500'000.0);
        backend.setSliceMode(0, QStringLiteral("NFM"));
        backend.setSliceSquelch(0, true, 65);
        check(backend.appliedSquelch(0) && backend.appliedSquelchLevel(0) == 65,
              "2m enables its FM squelch");
        reportedSql.reset();
        backend.setSliceFrequency(0, 7'223'000.0);
        backend.setSliceMode(0, QStringLiteral("LSB"));
        check(!backend.appliedSquelch(0) && reportedSql.has_value() && !*reportedSql,
              "40m does not inherit the 2m squelch and the slice reports it off");
        backend.setSliceSquelch(0, true, 30);
        backend.setSliceFrequency(0, 14'200'000.0);
        check(!backend.appliedSquelch(0), "20m keeps its own (untouched) squelch off");
        reportedSql.reset();
        backend.setSliceFrequency(0, 145'500'000.0);
        check(backend.appliedSquelch(0) && backend.appliedSquelchLevel(0) == 65
                  && reportedSql.value_or(false) && reportedLevel.value_or(-1) == 65,
              "2m recalls its own enabled squelch and threshold");
        backend.setSliceFrequency(0, 7'223'000.0);
        check(backend.appliedSquelch(0) && backend.appliedSquelchLevel(0) == 30,
              "40m recalls its own squelch independently of 2m");
        backend.setSliceSquelch(0, false, 30);
        backend.setSliceFrequency(0, 145'500'000.0);
        backend.setSliceSquelch(0, false, 65);
        backend.setSliceMode(0, QStringLiteral("USB"));
        backend.setSliceFrequency(0, 7'223'000.0);
        QObject::disconnect(bandSqlConn);
    }
    {
        // The slice audio level is remembered per band: an HF level must not
        // be what 2 m plays at, and each band gets its own level back.
        std::optional<double> reportedGain;
        const QMetaObject::Connection gainConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
                         [&](int id, const SliceDelta& delta) {
            if (id == 0 && delta.audioGain.has_value()) { reportedGain = *delta.audioGain; }
        });
        const int beforeGain = radio.commands.size();
        backend.setSliceFrequency(0, 7'223'000.0);
        backend.setSliceAudioGain(0, 60);
        backend.setSliceFrequency(0, 7'250'000.0);
        check(backend.appliedAudioGainPercent(0) == 60,
              "tuning inside a band leaves the volume alone");
        backend.setSliceFrequency(0, 145'500'000.0);
        backend.setSliceAudioGain(0, 12);
        reportedGain.reset();
        backend.setSliceFrequency(0, 7'223'000.0);
        check(backend.appliedAudioGainPercent(0) == 60
                  && reportedGain.has_value() && std::abs(*reportedGain - 60.0) < 1.0e-9,
              "40m recalls its own volume and reports it to the AF slider");
        reportedGain.reset();
        backend.setSliceFrequency(0, 145'500'000.0);
        check(backend.appliedAudioGainPercent(0) == 12
                  && reportedGain.has_value() && std::abs(*reportedGain - 12.0) < 1.0e-9,
              "2m recalls its own volume instead of the HF level");
        backend.setSliceFrequency(0, 7'223'000.0);
        backend.setSliceFrequency(0, 21'300'000.0);
        check(backend.appliedAudioGainPercent(0) == 60,
              "a band never visited inherits the level the slice arrives with");
        backend.setSliceAudioGain(0, 45);
        backend.setSliceFrequency(0, 7'223'000.0);
        check(backend.appliedAudioGainPercent(0) == 60,
              "a volume set on 15m does not change 40m");
        const QJsonObject savedBands = backend.currentOperatingState().extension
            .value(QStringLiteral("rx1Audio")).toObject()
            .value(QStringLiteral("gainBands")).toArray()[0].toObject();
        check(std::abs(savedBands.value(QStringLiteral("2m")).toDouble() - 0.12) < 1.0e-6
                  && std::abs(savedBands.value(QStringLiteral("40m")).toDouble() - 0.60) < 1.0e-6
                  && std::abs(savedBands.value(QStringLiteral("15m")).toDouble() - 0.45) < 1.0e-6,
              "per-band volumes persist under rx1Audio");
        backend.setSliceAudioGain(0, 100);
        QObject::disconnect(gainConn);
        Q_UNUSED(beforeGain);
    }
    const RestoredRadioState savedAnf = backend.currentOperatingState();
    SunSdrBackend recalledAnf;
    recalledAnf.applyRestoredState(savedAnf);
    check(recalledAnf.currentOperatingState().extension.value(QStringLiteral("rxDsp"))
          == savedAnf.extension.value(QStringLiteral("rxDsp")),
          "all slice ANF band preferences survive a new backend instance");
    // Runs LAST: the section holds the event loop for several seconds and
    // the RX2 topology checks above are sensitive to the session keepalive
    // pair landing inside their command window.
    // ---- overload from raw IQ at the rail drives the front-end selector ----
    {
        int overloadLevel = 0;
        const QMetaObject::Connection ovlConn = QObject::connect(&backend, &IRadioBackend::radioChanged,
            [&](const RadioDelta& d) { if (d.adcOverload) overloadLevel = *d.adcOverload; });
        backend.setPanAttenuator(QStringLiteral("0xe1000000"), 2);   // 0 dB
        backend.invokeExtension(QStringLiteral("sunsdr"), QStringLiteral("autoAttHoldSeconds"), 0, 1);
        backend.invokeExtension(QStringLiteral("sunsdr"), QStringLiteral("autoAttMode"), 0, QStringLiteral("classic"));
        check(backend.capabilities().hasHostAutoAttenuation && backend.appliedFrontEndState() == 2,
              "auto-att: SunSDR advertises host auto-attenuation, selector at 0 dB");
        auto clippedFrame = [](std::uint16_t sequence) {
            QByteArray bytes = iqFrame(sequence);
            for (std::size_t s = 0; s < kComplexSamplesPerDatagram; ++s) {
                const std::size_t off = kIqHeaderBytes + s * 6;
                // Little-endian int24 (getS24): +8388607 is FF FF 7F.
                bytes[int(off)] = char(0xff); bytes[int(off + 1)] = char(0xff); bytes[int(off + 2)] = 0x7f;
                bytes[int(off + 3)] = char(0xff); bytes[int(off + 4)] = char(0xff); bytes[int(off + 5)] = 0x7f;
            }
            return bytes;
        };
        std::uint16_t seq = 1000;
        for (int i = 0; i < 30 && backend.appliedFrontEndState() == 2; ++i) {
            radio.stream.writeDatagram(clippedFrame(seq++), QHostAddress::LocalHost, iqLocalPort);
            QDeadlineTimer window(50);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        check(overloadLevel == 2, "auto-att: raw IQ at the rail reports red");
        check(backend.appliedFrontEndState() < 2, "auto-att: Classic stepped the selector towards more attenuation");
        check(spinUntil([&]() { return backend.appliedFrontEndState() == 2; }, 4000),
              "auto-att: undo restores 0 dB after the hold with clean IQ");
        backend.invokeExtension(QStringLiteral("sunsdr"), QStringLiteral("autoAttMode"), 0, QStringLiteral("off"));
        QObject::disconnect(ovlConn);
    }

    // Network diagnostics: the stream's per-second window reaches RadioModel
    // through linkStatsUpdated, so the status bar is not stuck at "Off".
    {
        QList<IRadioBackend::LinkStats> ticks;
        const auto linkConn = QObject::connect(&backend, &IRadioBackend::linkStatsUpdated,
            [&](const IRadioBackend::LinkStats& s) { ticks.append(s); });
        // Feed IQ steadily (every 40 ms) for long enough to close windows.
        auto feed = [&](std::uint16_t first, std::uint16_t last) {
            for (std::uint16_t seq = first; seq <= last; ++seq) {
                radio.stream.writeDatagram(iqFrame(seq), QHostAddress::LocalHost, iqLocalPort);
                QDeadlineTimer pace(40);
                while (!pace.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
        };
        // Settle the sequence tracker after the earlier tests' jumps.
        feed(3000, 3030);
        check(!ticks.isEmpty() && ticks.last().reported && ticks.last().alive,
              "link stats: published once a second, reported and alive while IQ flows");
        const IRadioBackend::LinkStats before = backend.linkStats();
        check(before.reported && before.rxPackets > 0
                  && before.gapMs >= 0 && before.gapMaxMs >= before.gapMs
                  && before.txBytes > 0 && !before.localEndpoint.isEmpty(),
              "link stats: packets, delivery gap, idle TX bytes and endpoint");
        // Round trip by ICMP echo to the radio's address (loopback here).
        // Windows answers loopback ping; elsewhere the pinger is unsupported.
#ifdef Q_OS_WIN
        check(before.rttUs >= 0 && before.rttUs < 100000 && before.rttMs >= 0
                  && before.rttMaxUs >= before.rttUs,
              "link stats: ICMP echo round trip measured in microseconds");
#else
        check(before.rttMs == -1 && before.rttUs == -1,
              "link stats: no ICMP pinger on this platform, RTT not measured");
#endif
        check(before.tx.measured && !before.tx.keyed
                  && std::abs(before.tx.nominalPacketsPerSecond - 195.3125) < 1e-6
                  && (radio.txArrivalNs.isEmpty() || before.tx.packets > 0)
                  && before.tx.sendFailures == 0,
              "link stats: TX path measured, unkeyed, 195.3/s nominal, earlier key-downs counted");
        // Five datagrams lost on the wire, then a full window of clean IQ.
        feed(3036, 3070);
        const IRadioBackend::LinkStats after = backend.linkStats();
        check(after.rxPacketsLost - before.rxPacketsLost == 5
                  && after.rxPackets > before.rxPackets,
              "link stats: a five-datagram sequence gap counts as five lost");
        auto findStream = [](const IRadioBackend::LinkStats& s, const QString& name) {
            for (const auto& st : s.streams)
                if (st.name == name) return st;
            return IRadioBackend::LinkStream{};
        };
        const auto rx1Before = findStream(before, QStringLiteral("RX1 IQ"));
        const auto rx1After = findStream(after, QStringLiteral("RX1 IQ"));
        check(rx1After.packets > rx1Before.packets && rx1After.bytes > rx1Before.bytes
                  && rx1After.lost - rx1Before.lost == 5,
              "link stats: RX1 IQ stream carries its own packets, bytes and the five lost");
        // RX2 carried IQ earlier in this test, so it is listed with its own count.
        check(!after.streams.isEmpty() && after.streams.last().name == QStringLiteral("Telemetry")
                  && after.streams.last().lost == -1
                  && findStream(after, QStringLiteral("RX2 IQ")).packets > 0,
              "link stats: RX2 IQ listed once it has carried IQ; telemetry listed as unsequenced");
        // A silent link must stop beating.
        ticks.clear();
        spinUntil([&] { return ticks.size() >= 2; }, 3000);
        check(ticks.size() >= 2 && !ticks.last().alive,
              "link stats: a silent stream reads not alive");
        QObject::disconnect(linkConn);
    }

    backend.disconnectRadio();
    check(spinUntil([&]() { return disconnected; }) && !backend.isConnected(),
          "emits stop once and tears the session down");
    check(!backend.linkStats().reported, "link stats: not reported after disconnect");
    check(spinUntil([&]() { return !radio.commands.isEmpty()
                                  && radio.commands.last() == 2; }),
          "disconnect sends the stop-stream command once");
    return failures == 0 ? 0 : 1;
}
