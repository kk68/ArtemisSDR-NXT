// anan_backend_test — AnanBackend against a fake Protocol 2 radio on
// 127.0.0.1: restore, connect, first-frame promotion, tuning policy (shift
// inside the DDC window, recentre outside it), attenuator and antenna words,
// persistence round trip, disconnect. Ephemeral ports; hardware unreachable.

#include "core/backends/anan/AnanBackend.h"
#include "core/backends/hl2/Hl2FreqCal.h"
#include "core/backends/anan/AnanProtocol.h"
#include "core/backends/SliceDelta.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QJsonArray>
#include <cstring>
#include <QNetworkDatagram>
#include <QUdpSocket>

#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::anan;

namespace {

// Which side of the carrier the DUC's tone energy sits on: +1 for the tones
// at +hz in the packet's I+jQ, -1 for -hz, 0 when neither side wins by 10 dB.
// Concatenates the last `count` packets (240 samples each at 192 kHz), so a
// 700 Hz tone gets a few cycles to resolve.
int ducToneSign(const QList<QByteArray>& packets, int count, std::initializer_list<double> tonesHz)
{
    std::vector<std::complex<double>> x;
    for (int i = std::max(0, int(packets.size()) - count); i < packets.size(); ++i) {
        const QByteArray& p = packets[i];
        auto be24 = [&](int off) {
            std::int32_t v = (std::uint8_t(p[off]) << 16) | (std::uint8_t(p[off + 1]) << 8) | std::uint8_t(p[off + 2]);
            if (v & 0x800000) v -= 0x1000000;
            return v;
        };
        for (int s = 0; s < 240; ++s) x.emplace_back(double(be24(4 + s * 6)), double(be24(7 + s * 6)));
    }
    auto power = [&](double hz) {
        std::complex<double> acc{};
        for (std::size_t n = 0; n < x.size(); ++n)
            acc += x[n] * std::polar(1.0, -2.0 * std::numbers::pi * hz * double(n) / 192000.0);
        return std::norm(acc);
    };
    double up = 0.0, down = 0.0;
    for (const double hz : tonesHz) { up += power(hz); down += power(-hz); }
    if (up > 10.0 * down) return 1;
    if (down > 10.0 * up) return -1;
    return 0;
}

int g_failed = 0;

void check(bool ok, const char* name, const std::string& detail = {})
{
    std::printf("[%s] %s%s%s\n", ok ? " OK " : "FAIL", name,
                detail.empty() ? "" : " — ", detail.c_str());
    if (!ok) { ++g_failed; }
}

bool spinUntil(const std::function<bool()>& done, int timeoutMs = 4000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired())
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

std::uint32_t be32(const QByteArray& b, int off)
{
    return (std::uint32_t(std::uint8_t(b[off])) << 24) | (std::uint32_t(std::uint8_t(b[off + 1])) << 16)
         | (std::uint32_t(std::uint8_t(b[off + 2])) << 8) | std::uint32_t(std::uint8_t(b[off + 3]));
}

class FakeRadio final : public QObject {
public:
    bool bindAll()
    {
        for (int candidate = 31000; candidate < 60000; candidate += 20) {
            if (tryBind(candidate)) { return true; }
        }
        return false;
    }
    bool tryBind(int base)
    {
        release();
        if (!general.bind(QHostAddress::LocalHost, static_cast<quint16>(base - 1))) { return false; }
        for (int i = 0; i < 5; ++i) {
            if (!streams[i].bind(QHostAddress::LocalHost, static_cast<quint16>(base + i))) { release(); return false; }
        }
        if (!ddc0.bind(QHostAddress::LocalHost, static_cast<quint16>(base + 10))) { release(); return false; }
        if (!ddc2.bind(QHostAddress::LocalHost, static_cast<quint16>(base + 12))) { release(); return false; }
        if (!ddc3.bind(QHostAddress::LocalHost, static_cast<quint16>(base + 13))) { release(); return false; }
        portBase = base;
        generalPort = static_cast<quint16>(base - 1);
        connect(&general, &QUdpSocket::readyRead, this, [this]() { drain(general, generalPackets); });
        connect(&streams[0], &QUdpSocket::readyRead, this, [this]() { drain(streams[0], rxPackets); });
        connect(&streams[1], &QUdpSocket::readyRead, this, [this]() { drain(streams[1], txPackets); });
        connect(&streams[2], &QUdpSocket::readyRead, this, [this]() { drain(streams[2], hpPackets); });
        connect(&streams[4], &QUdpSocket::readyRead, this, [this]() { drain(streams[4], ducPackets); });
        return true;
    }
    void release()
    {
        general.close();
        for (auto& s : streams) { s.close(); }
        ddc2.close();
        ddc3.close();
        ddc0.close();
    }
    void drain(QUdpSocket& socket, QList<QByteArray>& into)
    {
        while (socket.hasPendingDatagrams()) {
            const QNetworkDatagram d = socket.receiveDatagram();
            clientAddress = d.senderAddress();
            clientPort = d.senderPort();
            into.append(d.data());
        }
    }
    // A quiet DDC2 stream, or a synchronized DDC0/1 pair, for host DSP.
    void sendIq(std::uint32_t seq, bool diversityPair = false, int window = 0)
    {
        std::array<std::uint8_t, kDdcIqPacketSize> raw{};
        raw[0] = seq >> 24; raw[1] = seq >> 16; raw[2] = seq >> 8; raw[3] = seq;
        raw[13] = 24; raw[15] = 238;
        for (int s = 0; s < kDdcSamplesPerPacket; ++s) {
            const double phase = 2.0 * std::numbers::pi * 1000.0 * (seq * 238.0 + s) / 192000.0;
            const std::int32_t i24 = static_cast<std::int32_t>(std::cos(phase) * 0.01 * 8388607.0);
            const std::int32_t q24 = static_cast<std::int32_t>(std::sin(phase) * 0.01 * 8388607.0);
            const std::size_t off = 16 + static_cast<std::size_t>(s) * 6;
            raw[off] = (i24 >> 16) & 0xff; raw[off + 1] = (i24 >> 8) & 0xff; raw[off + 2] = i24 & 0xff;
            raw[off + 3] = (q24 >> 16) & 0xff; raw[off + 4] = (q24 >> 8) & 0xff; raw[off + 5] = q24 & 0xff;
        }
        QUdpSocket& source = diversityPair ? ddc0 : window == 1 ? ddc3 : ddc2;
        source.writeDatagram(reinterpret_cast<const char*>(raw.data()), raw.size(), clientAddress, clientPort);
    }

    QUdpSocket general;
    QUdpSocket streams[5];
    QUdpSocket ddc2;
    QUdpSocket ddc3;
    QUdpSocket ddc0;
    int portBase = 0;
    quint16 generalPort = 0;
    QHostAddress clientAddress;
    quint16 clientPort = 0;
    QList<QByteArray> generalPackets, rxPackets, txPackets, hpPackets, ducPackets;
};

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    std::printf("ANAN backend test\n\n");

    FakeRadio radio;
    if (!radio.bindAll()) {
        std::printf("[FAIL] could not bind a fake radio port block on localhost\n");
        return 1;
    }

    AnanBackend backend;
    check(backend.capabilities().family == QStringLiteral("anan")
              && backend.capabilities().canTransmit
              && backend.capabilities().hasHostAutoNotch
              && backend.capabilities().maxSlices == 8
              && backend.capabilities().maxPanadapters == 2,
          "capabilities: family anan, host-modulated transmit, host ANF");
    check(backend.capabilities().txPowerAdcMeasuresVoltage,
          "capabilities: ANAN power calibration uses voltage-domain interpolation");
    check(backend.capabilities().hasHostNoiseReduction, "capabilities: host NNR");
    check(backend.capabilities().clientSettingsDomains.testFlag(
              RadioCapabilities::ClientSettingsDomain::Cw),
          "capabilities: keyer settings are client-owned and persist per radio");

    RestoredRadioState restored;
    restored.rfFrequencyHz = 14'200'000.0;
    restored.mode = QStringLiteral("USB");
    restored.agcMode = QStringLiteral("slow");
    restored.extension.insert(QStringLiteral("rfGain"),
        QJsonObject{{QStringLiteral("attenuatorDb"), 10},
                    {QStringLiteral("rxAntenna"), QStringLiteral("ANT2")},
                    {QStringLiteral("txAntenna"), QStringLiteral("ANT3")}});
    restored.extension.insert(QStringLiteral("tuningStepHz"), 100);
    // A manual threshold above -80 dBm: the legacy 0..100 scale saturates
    // there, the exact dBm under rxAgc must survive the round trip.
    restored.extension.insert(QStringLiteral("rxAgc"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("slow")},
                    {QStringLiteral("thresholdDbm"), -63}});
    backend.applyRestoredState(restored);
    const RestoredRadioState echoed = backend.currentOperatingState();
    check(echoed.extension.value(QStringLiteral("rxAgc")).toObject()
                  .value(QStringLiteral("thresholdDbm")).toInt() == -63
              && echoed.agcThreshold == 100,
          "restore: AGC threshold -63 dBm kept exactly under rxAgc (legacy scale saturates at 100)");
    check(echoed.rfFrequencyHz == 14'200'000.0 && echoed.mode == QStringLiteral("USB")
              && echoed.agcMode == QStringLiteral("slow") && echoed.sampleRateHz == 384'000
              && echoed.extension.value(QStringLiteral("rfGain")).toObject()
                     .value(QStringLiteral("attenuatorDb")).toInt() == 10
              && echoed.extension.value(QStringLiteral("tuningStepHz")).toInt() == 100,
          "restore: operating state round-trips");

    int connectedSignals = 0;
    QStringList errors;
    QList<QPair<int, SliceDelta>> slices;
    QList<QPair<QString, double>> panCenters;
    QObject::connect(&backend, &IRadioBackend::connected, [&] { ++connectedSignals; });
    QObject::connect(&backend, &IRadioBackend::connectionError, [&](const QString& e) { errors << e; });
    QObject::connect(&backend, &IRadioBackend::sliceChanged, [&](int id, const SliceDelta& d) { slices.append({id, d}); });
    QObject::connect(&backend, &IRadioBackend::panCenterBandwidthChanged,
                     [&](const QString& pan, double centerMhz, double) { panCenters.append({pan, centerMhz}); });
    int spectrumFrames = 0;
    QObject::connect(&backend, &IRadioBackend::spectrumFrameReady, [&](int, const QByteArray&) { ++spectrumFrames; });
    int waterfallRows = 0;
    QObject::connect(&backend, &IRadioBackend::waterfallRowReady, [&](int, const QByteArray&) { ++waterfallRows; });
    int audioFrames = 0;
    QObject::connect(&backend, &IRadioBackend::audioFrameReady, [&](const QByteArray&) { ++audioFrames; });

    RadioConnectRequest request;
    request.host = QStringLiteral("127.0.0.1");
    request.port = radio.generalPort;
    request.serial = QStringLiteral("00:1C:C0:A2:13:DD");
    request.params.insert(QStringLiteral("anan.portBase"), radio.portBase);
    backend.connectRadio(request);
    check(errors.isEmpty(), "connect: no immediate error", errors.join("; ").toStdString());
    check(spinUntil([&] { return radio.hpPackets.size() >= 1 && radio.rxPackets.size() >= 1; }),
          "connect: start sequence reached the radio");
    if (!radio.hpPackets.isEmpty() && !radio.rxPackets.isEmpty()) {
        const QByteArray& hp = radio.hpPackets.first();
        const QByteArray& rx = radio.rxPackets.first();
        check((std::uint8_t(hp[4]) & 0x03) == 0x01, "connect: run set, PTT clear");
        check(be32(hp, 17) == hzToPhaseWord(14'200'000ULL, 1.0), "connect: DDC2 at the restored frequency");
        check(std::uint8_t(hp[1443]) == 10, "connect: restored attenuator on the wire");
        check((std::uint8_t(hp[1432]) & 0x07) == 0x02 && (std::uint8_t(hp[1428]) & 0x07) == 0x04,
              "connect: restored RX ANT2 and TX ANT3");
        const std::uint32_t alex0 = be32(hp, 1432);
        check((alex0 & (1u << 1)) != 0, "connect: 20 m band-pass selected for the MkII board");
        // 384 kHz (0x0180 big-endian kHz) from connect: the rate is fixed,
        // like the SunSDR's 312.5 kHz, so no zoom ever rebuilds the DSP.
        check(std::uint8_t(rx[7]) == 0x04 && std::uint8_t(rx[29 + 1]) == 0x01
                  && std::uint8_t(rx[29 + 2]) == 0x80 && std::uint8_t(rx[4]) == 2,
              "connect: DDC2 enabled at 384 kHz on a two-ADC board");
    check(AnanBackend::fixedDdcRateHz(false) == 384'000 && AnanBackend::fixedDdcRateHz(true) == 48'000,
          "connect: low bandwidth mode fixes the session at 48 kHz (2.3 Mbit/s), otherwise 384 kHz");
        check(std::uint8_t(radio.generalPackets.first()[58]) == 0, "connect: PA disabled on receive");
    }
    check(!backend.isConnected() && connectedSignals == 0, "connect: not promoted before the first DDC frame");

    for (std::uint32_t seq = 1; seq <= 40; ++seq) { radio.sendIq(seq); }
    check(spinUntil([&] { return connectedSignals == 1; }), "connect: first DDC frame promotes to connected");
    check(backend.isConnected(), "connect: isConnected");
    bool sawInitialSlice = false;
    for (const auto& s : slices) {
        if (s.first == 0 && s.second.frequency && std::abs(*s.second.frequency - 14.2) < 1e-9
            && s.second.mode && *s.second.mode == QStringLiteral("USB") && s.second.rxAntennaList) {
            sawInitialSlice = true;
        }
    }
    check(sawInitialSlice, "initial state: slice A published with frequency, mode and antenna list");
    check(!panCenters.isEmpty() && panCenters.last().first == QStringLiteral("anan")
              && std::abs(panCenters.last().second - 14.2) < 1e-9,
          "initial state: pan centre published");

    // Keep the stream alive while the DSP settles
    for (std::uint32_t seq = 41; seq <= 400; ++seq) { radio.sendIq(seq); if (seq % 40 == 0) spinUntil([] { return false; }, 20); }
    check(spinUntil([&] { return spectrumFrames > 0; }, 3000), "dsp: spectrum frames flow");
    check(spinUntil([&] { return waterfallRows > 0; }, 3000), "dsp: native waterfall rows flow");
    check(spinUntil([&] { return backend.property("waterfallFrameBandwidthMhz").toDouble() > 0.1; }, 2000)
              && std::abs(backend.property("waterfallFrameBandwidthMhz").toDouble()
                          - backend.appliedDdcRateHz() * 0.85 / 1.0e6) < 0.002,
          "dsp: waterfall rows carry the full usable DDC span, not the display crop");
    // Antenna density with the existing Orion reference and exact Hann ENBW.
    // 384 kHz / 4096 bins need 1.5 * Fs / (N-1), not just Fs/N.
    {
        const double expect = -20.0 * std::log10(2.0) + 5.259
            - 10.0 * std::log10(1.5 * 384000.0 / 4095.0);
        check(std::abs(AnanBackend::spectrumDisplayOffsetDb(384000.0, 4096, 0, 0.0) - expect) < 1e-6,
              "spectrum: Thetis per-Hz display scale at 384 kHz");
        check(std::abs(AnanBackend::spectrumDisplayOffsetDb(192000.0, 4096, 0, 0.0)
                       - AnanBackend::spectrumDisplayOffsetDb(384000.0, 4096, 0, 0.0) - 3.0103) < 1e-3,
              "spectrum: halving the DDC rate halves the bin, +3.01 dB per bin, density unchanged");
        check(std::abs(AnanBackend::spectrumDisplayOffsetDb(384000.0, 4096, 20, 1.5) - (expect + 21.5)) < 1e-6,
              "spectrum: attenuation and trim add straight through");
    }
    check(audioFrames > 0, "dsp: audio frames flow");

    // Tune inside the window: shift only, DDC stays put
    const int hpBefore = radio.hpPackets.size();
    backend.setSliceFrequency(0, 14'230'000.0);
    check(spinUntil([&] { return radio.hpPackets.size() > hpBefore; }), "tune: high-priority sent");
    check(be32(radio.hpPackets.last(), 17) == hzToPhaseWord(14'200'000ULL, 1.0)
              && std::abs(backend.appliedDspShiftHz() - 30'000.0) < 1e-6
              && std::abs(backend.appliedDdcCenterHz() - 14'200'000.0) < 1e-6,
          "tune: 30 kHz inside the window shifts the DSP, DDC unchanged");
    check(be32(radio.hpPackets.last(), 329) == hzToPhaseWord(14'230'000ULL, 1.0), "tune: DUC follows the slice");

    // Tune outside the window: DDC recentres
    const int pansBefore = panCenters.size();
    backend.setSliceFrequency(0, 7'074'000.0);
    check(spinUntil([&] { return be32(radio.hpPackets.last(), 17) == hzToPhaseWord(7'074'000ULL, 1.0); }),
          "tune: leaving the window recentres DDC2");
    check(std::abs(backend.appliedDdcCenterHz() - 7'074'000.0) < 1e-6 && std::abs(backend.appliedDspShiftHz()) < 1e-6
              && panCenters.size() > pansBefore,
          "tune: pan centre republished");
    check((be32(radio.hpPackets.last(), 1432) & (1u << 4)) != 0, "tune: 40 m selects the 40/30 band-pass");

    // Zoom out past the flat 192 kHz region: the backend must pick 384 kHz,
    // rebuild the DSP and re-send the Rx-specific packet with the new rate.
    // The DDC runs at 384 kHz from connect (fixed, like the SunSDR's 312.5
    // kHz), so a zoom out to 300 kHz changes nothing on the wire.
    const int rxBeforeRate = radio.rxPackets.size();
    backend.setPanBandwidth(QStringLiteral("anan"), 300'000.0);
    check(spinUntil([&] { return std::abs(backend.appliedDisplayBandwidthHz() - 300'000.0) < 1e-6; })
              && std::uint8_t(radio.rxPackets.last()[29 + 1]) == 0x01
              && std::uint8_t(radio.rxPackets.last()[29 + 2]) == 0x80
              && radio.rxPackets.size() == rxBeforeRate,
          "rate: 384 kHz DDC on the wire from connect; a 300 kHz span sends nothing new");
    check(backend.appliedDdcRateHz() == 384'000
              && std::abs(backend.appliedDisplayBandwidthHz() - 300'000.0) < 1e-6,
          "rate: DSP rebuilt at 384 kHz, display trimmed to the request");
    check(!panCenters.isEmpty() && std::abs(panCenters.last().second - 7.074) < 1e-9,
          "rate: pan geometry republished at the same centre");
    spinUntil([] { return false; }, 200);   // let the throttle expire
    // Zoom back in: the rate must NOT drop. Every switch rebuilds the DSP
    // chain (seconds of audio dropout, waterfall restart), so the rate only
    // ever rises; the display crops the 100 kHz out of the 384 kHz DDC.
    const int rxBeforeZoomIn = radio.rxPackets.size();
    backend.setPanBandwidth(QStringLiteral("anan"), 100'000.0);
    check(spinUntil([&] { return std::abs(backend.appliedDisplayBandwidthHz() - 100'000.0) < 1e-6; }),
          "rate: 100 kHz span applied to the display");
    spinUntil([] { return false; }, 300);
    check(backend.appliedDdcRateHz() == 384'000 && radio.rxPackets.size() == rxBeforeZoomIn,
          "rate: a zoom in keeps the 384 kHz DDC and sends no Rx-specific packet");
    check(backend.currentOperatingState().sampleRateHz == 384'000
              && std::abs(backend.currentOperatingState().extension
                              .value(QStringLiteral("displayBandwidthHz")).toDouble() - 100'000.0) < 1e-6,
          "rate: rate and span persisted");

    backend.setPanAttenuator(QStringLiteral("anan"), 20);
    check(spinUntil([&] { return std::uint8_t(radio.hpPackets.last()[1443]) == 20; }), "attenuator: 20 dB on the wire");

    // Meter trim per band|antenna: a number trims the current key, a map a
    // named key; the active trim follows band and antenna changes.
    backend.setSliceFrequency(0, 7'100'000.0);
    backend.setSliceRxAntenna(0, QStringLiteral("ANT1"));
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("meterCalibrationTrimDb"), 0, -12.0);
    check(std::abs(backend.appliedMeterTrimDb() + 12.0) < 1e-9, "trim: -12 dB applied on 40m|ANT1");
    check(std::abs(backend.currentOperatingState().extension.value(QStringLiteral("meterCalibrationTrims"))
                       .toObject().value(QStringLiteral("40m|ANT1")).toDouble() + 12.0) < 1e-9,
          "trim: persisted under 40m|ANT1");
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("meterCalibrationTrimDb"), 0,
                            QVariantMap{{QStringLiteral("key"), QStringLiteral("20m|ANT1")},
                                        {QStringLiteral("trimDb"), -5.0}});
    check(std::abs(backend.appliedMeterTrimDb() + 12.0) < 1e-9, "trim: naming another key leaves the active trim alone");
    backend.setSliceFrequency(0, 14'100'000.0);
    check(std::abs(backend.appliedMeterTrimDb() + 5.0) < 1e-9, "trim: moving to 20 m switches to the 20m|ANT1 trim");
    backend.setSliceRxAntenna(0, QStringLiteral("ANT2"));
    check(std::abs(backend.appliedMeterTrimDb()) < 1e-9, "trim: an untrimmed band|antenna falls back to the default (0)");
    backend.setSliceFrequency(0, 7'074'000.0);
    backend.setSliceRxAntenna(0, QStringLiteral("ANT1"));
    check(std::abs(backend.appliedMeterTrimDb() + 12.0) < 1e-9, "trim: back on 40m|ANT1 the -12 dB returns");

    // ---- preamp positions and overload-driven auto-attenuation ----
    backend.setPanPreamp(QStringLiteral("anan"), 1);
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[1403]) & 0x01) != 0; }),
          "preamp: ON sets the preamp bit in the high-priority packet");
    backend.setPanPreamp(QStringLiteral("anan"), 0);
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[1403]) & 0x01) == 0; }),
          "preamp: OFF clears it");
    {
        int overloadLevel = 0;
        int attenuatorReported = -1;
        const QMetaObject::Connection ovlConn = QObject::connect(&backend, &IRadioBackend::radioChanged,
            [&](const RadioDelta& d) { if (d.adcOverload) overloadLevel = *d.adcOverload; });
        const QMetaObject::Connection attConn = QObject::connect(&backend, &IRadioBackend::panAttenuatorChanged,
            [&](const QString&, int step) { attenuatorReported = step; });
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("autoAttHoldSeconds"), 0, 1);
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("autoAttMode"), 0, QStringLiteral("classic"));
        check(backend.autoAttMode() == AutoAttMode::Classic
                  && backend.currentOperatingState().extension.value(QStringLiteral("rfGain")).toObject()
                         .value(QStringLiteral("autoAttMode")).toString() == QStringLiteral("classic"),
              "auto-att: Classic selected through the extension verb and persisted");
        // The radio reports ADC0 overload in its status packet (60 bytes from
        // the status port: seq, then body[1] = overload bits).
        // The PA detectors never read zero unkeyed: KK68's 7000DLE idles at
        // 12 forward / 7 reflected, which the backend must learn as each
        // detector's zero instead of the Thetis reference radio's 32 / 28.
        auto sendStatus = [&](std::uint32_t seq, bool overload) {
            QByteArray status(60, 0);
            status[0] = char(seq >> 24); status[1] = char(seq >> 16); status[2] = char(seq >> 8); status[3] = char(seq);
            status[4 + 1] = overload ? 0x01 : 0x00;
            status[15] = 12; // forward ADC idle
            status[23] = 7;  // reverse ADC idle
            radio.streams[0].writeDatagram(status, radio.clientAddress, radio.clientPort);
        };
        std::uint32_t statusSeq = 1;
        const int before = backend.appliedAttenuatorDb();
        for (int i = 0; i < 30 && attenuatorReported <= before; ++i) {
            sendStatus(statusSeq++, true);
            QDeadlineTimer window(50);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        check(overloadLevel == 2, "auto-att: sustained overload reports red to the model");
        check(attenuatorReported > before && backend.appliedAttenuatorDb() > before,
              "auto-att: Classic bumped the attenuator on red");
        check(spinUntil([&] { return std::uint8_t(radio.hpPackets.last()[1443]) == backend.appliedAttenuatorDb(); }),
              "auto-att: the bump reached the DAT-31 on the wire");
        // Quiet: the counter decays, the badge clears, and after the 1 s hold the bump is undone.
        check(spinUntil([&] { return overloadLevel == 0; }, 4000), "auto-att: overload clears after quiet ticks");
        check(spinUntil([&] { return backend.appliedAttenuatorDb() == before; }, 4000),
              "auto-att: Classic undo restores the operator's level after the hold");
        // Keyed: an overload must not move the attenuator.
        backend.setTune(true, 5);
        for (int i = 0; i < 8; ++i) {
            sendStatus(statusSeq++, true);
            QDeadlineTimer window(50);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        check(backend.appliedAttenuatorDb() == before, "auto-att: no movement while keyed");
        double nativeForward = -1.0;
        double nativeSwr = -1.0;
        const auto meterConnection = QObject::connect(&backend, &IRadioBackend::meterUpdate,
            [&](const QString& id, double value) {
                if (id == QStringLiteral("TX:FWDPWR")) { nativeForward = value; }
                if (id == QStringLiteral("TX:SWR")) { nativeSwr = value; }
            });
        for (int i = 0; i < 5; ++i) {
            QByteArray status(kStatusPacketSize, '\0');
            const std::uint32_t seq = statusSeq++;
            status[0] = char(seq >> 24); status[1] = char(seq >> 16);
            status[2] = char(seq >> 8); status[3] = char(seq);
            status[14] = 8; // forward ADC 2048
            status[22] = 4; // reverse ADC 1024
            radio.streams[0].writeDatagram(status, radio.clientAddress, radio.clientPort);
            QDeadlineTimer window(110);
            while (!window.hasExpired()) { QCoreApplication::processEvents(QEventLoop::AllEvents, 5); }
        }
        const double fwd = std::pow((2048.0 - 12) * 5.0 / 4095.0, 2) / 0.12;
        const double rev = std::pow((1024.0 - 7) * 5.0 / 4095.0, 2) / 0.15;
        const double rho = std::sqrt(rev / fwd);
        const double thetisFwd = std::pow((2048.0 - 32) * 5.0 / 4095.0, 2) / 0.12;
        check(std::abs(nativeForward - fwd) < 0.001,
              "telemetry: 7000DLE forward detector scaling from the learned idle zero");
        check(std::abs(nativeForward - thetisFwd) > 0.1,
              "telemetry: the Thetis reference radio's fixed 32-count offset is not applied");
        check(std::abs(nativeSwr - (1 + rho) / (1 - rho)) < 0.001,
              "telemetry: SWR uses the separate reflected detector scaling and its own learned zero");
        QObject::disconnect(meterConnection);
        backend.setTune(false);
        check(spinUntil([&] { return overloadLevel == 0; }, 4000), "auto-att: settles after unkey");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("autoAttMode"), 0, QStringLiteral("off"));
        QObject::disconnect(ovlConn);
        QObject::disconnect(attConn);
    }

    backend.setSliceRxAntenna(0, QStringLiteral("EXT1"));
    check(spinUntil([&] { return (be32(radio.hpPackets.last(), 1432) & (1u << 9)) != 0; }),
          "antenna: EXT1 drives the RX-only mux");
    check((be32(radio.hpPackets.last(), 1432) & (1u << 14)) != 0, "antenna: EXT1 on the MkII uses RX master-in (bit 14)");

    backend.setSliceMode(0, QStringLiteral("CWU"));
    check(backend.appliedDspMode() == WdspChannel::Mode::Cwu, "mode: CWU applied to the DSP");
    backend.setSliceAutoNotch(0, true);
    check(!backend.currentOperatingState().extension.value(QStringLiteral("rxDsp")).toObject()
               .value(QStringLiteral("autoNotch")).toBool(),
          "anf: refused in CW so the wanted tone survives");
    backend.setSliceMode(0, QStringLiteral("LSB"));
    backend.setSliceAutoNotch(0, true);
    check(backend.currentOperatingState().extension.value(QStringLiteral("rxDsp")).toObject()
               .value(QStringLiteral("autoNotch")).toBool(),
          "anf: accepted in LSB and persisted");
    {
        // Manual notches: declared like the SunSDR's, placed in WDSP on the
        // live receiver, moved and removed by the id the backend minted,
        // and gone again after a reconnect.
        check(backend.capabilities().maxNotchFilters == 1024
                  && !backend.capabilities().notchHasDepth
                  && backend.capabilities().notchMinWidthHz == hl2::Hl2RxDsp::kMinNotchWidthHz
                  && backend.capabilities().notchMaxWidthHz == 6000.0,
              "tnf: capability declares the host notch engine and its bounds");
        int notchChangedCount = 0, notchRemovedCount = 0, lastNotchId = -1;
        NotchDelta lastNotch;
        auto changedConn = QObject::connect(&backend, &IRadioBackend::notchChanged,
            [&](int id, const NotchDelta& delta) { ++notchChangedCount; lastNotchId = id; lastNotch = delta; });
        auto removedConn = QObject::connect(&backend, &IRadioBackend::notchRemoved,
            [&](int) { ++notchRemovedCount; });
        const double center = backend.appliedDdcCenterHz() + 1'500.0;
        backend.createNotch(center, 10.0);
        check(notchChangedCount == 1 && lastNotchId > 0
                  && lastNotch.centerHz && *lastNotch.centerHz == center
                  && lastNotch.widthHz && *lastNotch.widthHz == hl2::Hl2RxDsp::kMinNotchWidthHz
                  && lastNotch.active && *lastNotch.active,
              "tnf: create reports the id, the centre and the width clamped to the DSP's floor");
        check(backend.appliedNotchCount(0) == 1, "tnf: WDSP holds the notch on the live receiver");
        const int firstId = lastNotchId;
        backend.createNotch(center + 800.0, 200.0);
        check(notchChangedCount == 2 && lastNotchId == firstId + 1 && backend.appliedNotchCount(0) == 2,
              "tnf: a second notch gets the next id and its own WDSP entry");
        NotchDelta move;
        move.centerHz = center + 100.0;
        move.widthHz = 9000.0;
        move.active = false;
        backend.setNotch(firstId, move);
        check(notchChangedCount == 3 && lastNotchId == firstId
                  && *lastNotch.centerHz == center + 100.0 && *lastNotch.widthHz == 6000.0
                  && !*lastNotch.active,
              "tnf: a move reports the clamped width and the bypass");
        backend.setNotch(9999, move);
        check(notchChangedCount == 3, "tnf: an unknown id is ignored");
        backend.setNotchesEnabled(false);
        check(!backend.appliedNotchesEnabled(), "tnf: global bypass remembered");
        backend.setNotchesEnabled(true);
        backend.removeNotch(firstId);
        check(notchRemovedCount == 1 && backend.appliedNotchCount(0) == 1,
              "tnf: remove drops the WDSP entry and reports the id");
        backend.removeNotch(firstId);
        check(notchRemovedCount == 1, "tnf: removing twice is a no-op");
        QObject::disconnect(changedConn);
        QObject::disconnect(removedConn);
    }
    {
        // Squelch: remembered per band. Enabled on 40 m, absent on 20 m,
        // recalled on the way back, and reported through the slice delta.
        std::optional<bool> sqlOn;
        std::optional<int> sqlLevel;
        const auto sqlConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) {
                if (id == 0 && d.squelchOn.has_value()) { sqlOn = *d.squelchOn; sqlLevel = d.squelchLevel; }
            });
        const auto squelchBands = [&] {
            return backend.currentOperatingState().extension.value(QStringLiteral("rxDsp")).toObject()
                .value(QStringLiteral("squelchBands")).toObject();
        };
        backend.setSliceSquelch(0, true, 35);
        check(sqlOn.value_or(false) && sqlLevel.value_or(-1) == 35
                  && squelchBands().value(QStringLiteral("40m")).toObject().value(QStringLiteral("on")).toBool()
                  && squelchBands().value(QStringLiteral("40m")).toObject().value(QStringLiteral("level")).toInt() == 35,
              "squelch: enabled on 40m, reported and persisted under the band");
        sqlOn.reset();
        backend.setSliceFrequency(0, 14'200'000.0);
        check(spinUntil([&] { return sqlOn.has_value(); }) && !*sqlOn
                  && !squelchBands().contains(QStringLiteral("20m")),
              "squelch: 20m does not inherit the 40m squelch");
        sqlOn.reset();
        backend.setSliceFrequency(0, 7'074'000.0);
        check(spinUntil([&] { return sqlOn.has_value(); }) && *sqlOn && sqlLevel.value_or(-1) == 35,
              "squelch: 40m recalls its own squelch and threshold");
        backend.setSliceSquelch(0, false, 35);
        check(!sqlOn.value_or(true)
                  && !squelchBands().value(QStringLiteral("40m")).toObject().value(QStringLiteral("on")).toBool(),
              "squelch: disabled on 40m and persisted");
        QObject::disconnect(sqlConn);
    }
    backend.setSliceNoiseReduction(0, true, 80);
    {
        const QJsonObject rxDsp = backend.currentOperatingState().extension
            .value(QStringLiteral("rxDsp")).toObject();
        check(rxDsp.value(QStringLiteral("noiseReduction")).toBool()
                  && rxDsp.value(QStringLiteral("noiseReductionLevel")).toInt() == 80,
              "nnr: enable and level persisted");
    }
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("nnrModel"), 0, 1);
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("noiseStagesAfterAgc"), 0, true);
    {
        const QJsonObject rxDsp = backend.currentOperatingState().extension
            .value(QStringLiteral("rxDsp")).toObject();
        check(rxDsp.value(QStringLiteral("nnrModel")).toInt() == 1
                  && rxDsp.value(QStringLiteral("noiseStagesAfterAgc")).toBool(),
              "nnr: model and stage placement persisted from the extension verbs");
    }

    const RestoredRadioState after = backend.currentOperatingState();
    check(after.rfFrequencyHz == 7'074'000.0 && after.mode == QStringLiteral("LSB")
              && after.extension.value(QStringLiteral("rfGain")).toObject()
                     .value(QStringLiteral("attenuatorDb")).toInt() == 20
              && after.extension.value(QStringLiteral("rfGain")).toObject()
                     .value(QStringLiteral("rxAntenna")).toString() == QStringLiteral("EXT1"),
          "persist: frequency, attenuator and antenna captured");
    int audioStateChanges = 0;
    const QMetaObject::Connection audioConn = QObject::connect(
        &backend, &IRadioBackend::operatingStateChanged, [&] { ++audioStateChanges; });
    backend.setSliceAudioGain(0, 35);
    backend.setSliceAudioPan(0, 70);
    backend.setSliceAudioMute(0, true);
    QObject::disconnect(audioConn);
    {
        const QJsonObject rx1Audio = backend.currentOperatingState().extension
            .value(QStringLiteral("rx1Audio")).toObject();
        check(audioStateChanges == 3
                  && std::abs(rx1Audio.value(QStringLiteral("audioGain")).toDouble() - 0.35) < 1e-6
                  && rx1Audio.value(QStringLiteral("audioPan")).toInt() == 70
                  && rx1Audio.value(QStringLiteral("muted")).toBool(),
              "persist: slice audio gain, pan and mute captured and flagged for the memory");
        AnanBackend fresh;
        RestoredRadioState audioState;
        audioState.extension.insert(QStringLiteral("rx1Audio"), rx1Audio);
        fresh.applyRestoredState(audioState);
        const QJsonObject again = fresh.currentOperatingState().extension
            .value(QStringLiteral("rx1Audio")).toObject();
        check(std::abs(again.value(QStringLiteral("audioGain")).toDouble() - 0.35) < 1e-6
                  && again.value(QStringLiteral("audioPan")).toInt() == 70
                  && again.value(QStringLiteral("muted")).toBool(),
              "persist: slice audio restores into a fresh backend");
    }
    backend.setSliceAudioMute(0, false);
    {
        // The slice audio level is remembered per band and reported on a
        // band change so the AF slider follows the slice.
        std::optional<double> gain;
        const auto gainConn = QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) { if (id == 0 && d.audioGain.has_value()) { gain = *d.audioGain; } });
        const double startHz = backend.currentOperatingState().rfFrequencyHz;
        backend.setSliceFrequency(0, 7'074'000.0);
        backend.setSliceAudioGain(0, 60);
        backend.setSliceFrequency(0, 14'200'000.0);
        backend.setSliceAudioGain(0, 15);
        gain.reset();
        backend.setSliceFrequency(0, 7'074'000.0);
        check(spinUntil([&] { return gain.has_value(); }) && std::abs(*gain - 60.0) < 1e-9,
              "audio: 40m recalls its own volume");
        gain.reset();
        backend.setSliceFrequency(0, 14'200'000.0);
        check(spinUntil([&] { return gain.has_value(); }) && std::abs(*gain - 15.0) < 1e-9,
              "audio: 20m recalls its own volume");
        const QJsonObject bands = backend.currentOperatingState().extension
            .value(QStringLiteral("rx1Audio")).toObject().value(QStringLiteral("gainBands")).toObject();
        check(std::abs(bands.value(QStringLiteral("40m")).toDouble() - 0.60) < 1e-6
                  && std::abs(bands.value(QStringLiteral("20m")).toDouble() - 0.15) < 1e-6,
              "audio: per-band volumes persist under rx1Audio");
        // On the heap: a third backend object in main()'s frame overflows
        // the default 1 MB stack before the first check runs.
        const auto recalledOwner = std::make_unique<AnanBackend>();
        AnanBackend& recalled = *recalledOwner;
        RestoredRadioState recalledState;
        recalledState.rfFrequencyHz = 7'074'000.0;
        recalledState.extension.insert(QStringLiteral("rx1Audio"), QJsonObject{
            {QStringLiteral("audioGain"), 0.15}, {QStringLiteral("gainBands"), bands}});
        recalled.applyRestoredState(recalledState);
        check(std::abs(recalled.currentOperatingState().extension.value(QStringLiteral("rx1Audio"))
                           .toObject().value(QStringLiteral("audioGain")).toDouble() - 0.60) < 1e-6,
              "audio: a restore starts on the restored band's own volume");
        QObject::disconnect(gainConn);
        backend.setSliceFrequency(0, startHz);
        backend.setSliceAudioGain(0, 35);
    }

    // ---- transmit (A4): setpoints, TUNE carrier, MOX with PC audio ----
    check(backend.capabilities().canTransmit && backend.capabilities().hostModulates
              && backend.capabilities().takesTxAudioOverSeam && backend.capabilities().hasTxFilterControls,
          "tx: capabilities advertise host-modulated transmit over the seam");
    check(AnanBackend::driveByteForPercent(0) == 0 && AnanBackend::driveByteForPercent(100) == 255
              && AnanBackend::driveByteForPercent(10) == 26,
          "tx: drive byte is linear 0..255");
    check(AnanBackend::txBandKeyForHz(7'074'000.0) == QStringLiteral("40m")
              && AnanBackend::txBandKeyForHz(14'200'000.0) == QStringLiteral("20m")
              && AnanBackend::txBandKeyForHz(5'000'000.0) == QStringLiteral("GEN"),
          "tx: band keys match the SunSDR shape");
    backend.setTxPower(40);
    backend.setTunePower(15);
    backend.setMicGain(60);
    backend.setTxFilter(200, 2800);
    {
        const QJsonObject band = backend.currentOperatingState().extension
            .value(QStringLiteral("txSetpoints")).toObject()
            .value(QStringLiteral("bands")).toObject()
            .value(QStringLiteral("40m")).toObject();
        check(band.value(QStringLiteral("drivePercent")).toInt() == 40
                  && band.value(QStringLiteral("tunePercent")).toInt() == 15
                  && band.value(QStringLiteral("micGain")).toInt() == 60
                  && band.value(QStringLiteral("filterLowHz")).toInt() == 200
                  && band.value(QStringLiteral("filterHighHz")).toInt() == 2800,
              "tx: RF power, tune power, mic gain and filter persist per band");
        AnanBackend fresh;
        RestoredRadioState txState;
        txState.rfFrequencyHz = 7'074'000.0;
        txState.extension.insert(QStringLiteral("txSetpoints"),
            backend.currentOperatingState().extension.value(QStringLiteral("txSetpoints")));
        fresh.applyRestoredState(txState);
        check(fresh.appliedTxDrivePercent() == 40 && fresh.appliedTunePercent() == 15,
              "tx: setpoints restore into a fresh backend on the same band");
    }
    check(backend.txSessionState() == TxSessionState::Rx, "tx: session idle before keying");

    // The model's calibrated drive travels through the same verbs the SunSDR
    // uses; the setpoint (15) is what persists, the calibrated value (9) is
    // what reaches the drive byte.
    check(backend.property("separateWaterfallRows").toBool(),
          "waterfall: the backend's own full-span rows are the only rows (no spectrum-synthesised second feed)");
    check(backend.capabilities().hasHostTxDriveCalibration
              && backend.capabilities().txDriveCalibrationNamespace == QStringLiteral("anan"),
          "tx: advertises host drive calibration under the anan namespace");
    backend.setTunePower(15);
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("tuneHardwareDrivePercent"), 0, 9);
    // TUNE: PA enabled, drive byte, PTT bit, carrier on the DUC at 800 packets/s.
    const int hpKey = radio.hpPackets.size();
    backend.setTune(true, -1);
    check(backend.txSessionState() == TxSessionState::Transmitting, "tune: session transmitting");
    check(spinUntil([&] { return radio.hpPackets.size() > hpKey
                                 && (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) != 0; }),
          "tune: PTT bit set in the high-priority packet");
    check(std::uint8_t(radio.hpPackets.last()[345]) == AnanBackend::driveByteForPercent(9),
          "tune: drive byte carries the CALIBRATED tune drive, not the setpoint");
    check(backend.appliedTunePercent() == 15, "tune: the persisted setpoint stays at 15");
    check(std::uint8_t(radio.generalPackets.last()[58]) == 0x01, "tune: PA enabled in the general packet");
    check(std::uint8_t(radio.hpPackets.last()[1443]) == 31 && std::uint8_t(radio.hpPackets.last()[1442]) == 31,
          "tune: both ADC attenuators parked at 31 dB while keyed (receiver protection)");
    check(!radio.txPackets.isEmpty() && std::uint8_t(radio.txPackets.last()[59]) == 31
              && std::uint8_t(radio.txPackets.last()[58]) == 31,
          "tune: TX-specific keyed attenuation 31 dB reached the radio before PTT");
    check((be32(radio.hpPackets.last(), 1432) & (1u << 27)) != 0, "tune: Alex0 T/R bit set while keyed");
    check(spinUntil([&] { return radio.ducPackets.size() >= 50; }, 2000), "tune: DUC packets flow on 1029");
    {
        const int before = radio.ducPackets.size();
        QDeadlineTimer window(500);
        while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const int delivered = radio.ducPackets.size() - before;
        std::printf("       DUC rate: %d packets in 500 ms\n", delivered);
        check(delivered >= 360 && delivered <= 440, "tune: DUC stream paced at 800 packets/s (+/- 10 %)");
        const QByteArray& last = radio.ducPackets.last();
        check(last.size() == int(kDucIqPacketSize), "tune: DUC packet is 1444 bytes");
        auto be24 = [](const QByteArray& b, int off) {
            std::int32_t v = (std::uint8_t(b[off]) << 16) | (std::uint8_t(b[off + 1]) << 8) | std::uint8_t(b[off + 2]);
            if (v & 0x800000) v -= 0x1000000;
            return v;
        };
        check(be24(last, 4) > 8'000'000 && be24(last, 7) == 0, "tune: carrier is DC on the DUC (I near full scale, Q zero)");
        const std::uint32_t seqA = be32(radio.ducPackets[radio.ducPackets.size() - 2], 0);
        const std::uint32_t seqB = be32(last, 0);
        check(seqB == seqA + 1, "tune: DUC sequence increments by one");
    }
    const int genBeforeUnkey = radio.generalPackets.size();
    backend.setTune(false);
    check(spinUntil([&] { return std::uint8_t(radio.hpPackets.last()[1443]) == backend.appliedAttenuatorDb(); }),
          "tune: receive attenuation restored after unkey");
    check(backend.txSessionState() == TxSessionState::Rx, "tune off: session back to Rx");
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) == 0; }),
          "tune off: PTT bit cleared");
    check(spinUntil([&] { return radio.generalPackets.size() > genBeforeUnkey
                                 && std::uint8_t(radio.generalPackets.last()[58]) == 0; }),
          "tune off: PA disabled again");
    {
        const int before = radio.ducPackets.size();
        QDeadlineTimer window(100);
        while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        check(radio.ducPackets.size() == before, "tune off: DUC stream stopped");
    }

    // MOX with PC audio: silence until audio arrives, then modulation.
    int moxLsbSign = 0;
    radio.ducPackets.clear();
    // The hardware percent is provisional (1:1) until the model hands the
    // calibrated value over, and goes provisional again on a band change:
    // the model re-sends before every MOX key (RadioModel::pushCalibratedDrive).
    backend.setTxPower(41);
    check(!backend.txDriveCalibrated(), "drive: 1:1 after a setpoint change is provisional");
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("txHardwareDrivePercent"), 0, 33);
    check(backend.txDriveCalibrated(), "drive: calibrated once the verb lands");
    backend.setSliceFrequency(0, 14'200'000.0);
    check(!backend.txDriveCalibrated(), "drive: a band change makes the percent provisional again");
    backend.setSliceFrequency(0, 7'074'000.0);
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("txHardwareDrivePercent"), 0, 33);
    backend.setKeying(true);
    check(backend.txSessionState() == TxSessionState::Transmitting, "mox: session transmitting");
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) != 0; }), "mox: PTT set");
    check(std::uint8_t(radio.hpPackets.last()[345]) == AnanBackend::driveByteForPercent(33),
          "mox: drive byte carries the calibrated RF drive");
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("txHardwareDrivePercent"), 0, 47);
    check(spinUntil([&] { return std::uint8_t(radio.hpPackets.last()[345]) == AnanBackend::driveByteForPercent(47); }),
          "mox: a calibrated drive update while keyed reaches the wire at once");
    // Regression (live 2026-12-01, ANAN-7000DLE: RF Power 87 W keyed via CAT
    // at ~170 W). RadioModel now hands the calibrated drive over before EVERY
    // key, CAT clients repeat their key command while keyed, and the uncal-
    // ibrated 1:1 byte must never reach a keyed PA.
    {
        const auto settle = [] {
            QDeadlineTimer window(60);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        };
        backend.setTxPower(41);
        settle();
        check(backend.txDriveCalibrated()
                  && std::uint8_t(radio.hpPackets.last()[345]) == AnanBackend::driveByteForPercent(47),
              "drive: re-sending the same setpoint while keyed keeps the calibrated drive");
        backend.setTxPower(80);
        settle();
        check(!backend.txDriveCalibrated()
                  && std::uint8_t(radio.hpPackets.last()[345]) == AnanBackend::driveByteForPercent(47),
              "drive: a new setpoint while keyed never puts the 1:1 byte on the wire");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("txHardwareDrivePercent"), 0, 47);
        backend.setTxPower(41);
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("txHardwareDrivePercent"), 0, 47);
    }
    check(spinUntil([&] { return radio.ducPackets.size() >= 20; }), "mox: DUC packets flow");
    {
        auto be24 = [](const QByteArray& b, int off) {
            std::int32_t v = (std::uint8_t(b[off]) << 16) | (std::uint8_t(b[off + 1]) << 8) | std::uint8_t(b[off + 2]);
            if (v & 0x800000) v -= 0x1000000;
            return v;
        };
        bool silent = true;
        for (const QByteArray& p : radio.ducPackets) {
            for (int s = 0; s < 240 && silent; ++s) silent = be24(p, 4 + s * 6) == 0 && be24(p, 7 + s * 6) == 0;
        }
        check(silent, "mox: DUC carries silence before any audio arrives");
        // 24 kHz stereo int16, 1 kHz tone, fed in 10 ms slices for 600 ms.
        std::uint64_t n = 0;
        for (int slice = 0; slice < 60; ++slice) {
            QByteArray pcm(240 * 4, 0);
            auto* out = reinterpret_cast<std::int16_t*>(pcm.data());
            for (int i = 0; i < 240; ++i, ++n) {
                const auto v = static_cast<std::int16_t>(std::sin(2.0 * std::numbers::pi * 1000.0 * n / 24000.0) * 8000.0);
                out[2 * i] = v;
                out[2 * i + 1] = v;
            }
            backend.submitTxAudio(pcm, 24'000, false);
            QDeadlineTimer window(10);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        }
        bool modulated = false;
        for (int i = radio.ducPackets.size() - 1; i >= 0 && i >= radio.ducPackets.size() - 200 && !modulated; --i) {
            const QByteArray& p = radio.ducPackets[i];
            for (int s = 0; s < 240 && !modulated; ++s) modulated = std::abs(be24(p, 4 + s * 6)) > 100'000;
        }
        check(modulated, "mox: DUC carries modulation once PC audio arrives");
        moxLsbSign = ducToneSign(radio.ducPackets, 200, {1000.0});
        check(moxLsbSign != 0, "mox: the 1 kHz LSB speech tone sits on one side of the carrier");
    }
    backend.setKeying(false);
    check(backend.txSessionState() == TxSessionState::Rx, "mox off: back to Rx");
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) == 0; }), "mox off: PTT cleared");

    // ---- PureSignal: the synced feedback pair while keyed ----
    QVariantMap psStatus;   // the unsolicited status map (request id "PS" + 1)
    QObject::connect(&backend, &AnanBackend::extensionResult, [&](quint64 id, const QVariant& v) {
        if (id == 0x50530001ULL) psStatus = v.toMap();
    });
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("pureSignal"), 0,
                            QVariantMap{{QStringLiteral("enabled"), true},
                                        {QStringLiteral("feedbackAttDb"), 12}});
    check(backend.pureSignalEnabled() && backend.pureSignalFeedbackAttDb() == 12, "ps: enabled with 12 dB feedback attenuation");
    check(backend.currentOperatingState().extension.value(QStringLiteral("pureSignal")).toObject()
              .value(QStringLiteral("enabled")).toBool(),
          "ps: persisted");
    const int rxBeforePs = radio.rxPackets.size();
    backend.setKeying(true);
    check(spinUntil([&] { return radio.rxPackets.size() > rxBeforePs
                                 && (std::uint8_t(radio.rxPackets.last()[7]) & 0x01) != 0
                                 && std::uint8_t(radio.rxPackets.last()[1363]) == 0x02; }),
          "ps: keyed with DDC0 enabled and DDC1 folded into it");
    check(std::uint8_t(radio.rxPackets.last()[17 + 1]) == 0 && std::uint8_t(radio.rxPackets.last()[17 + 2]) == 192
              && std::uint8_t(radio.rxPackets.last()[23]) == 2
              && (std::uint8_t(radio.rxPackets.last()[7]) & 0x04) != 0,
          "ps: DDC0 at 192 kHz, DDC1 on ADC index 2 (the exciter loopback), DDC2 still receiving");
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) != 0
                                 && be32(radio.hpPackets.last(), 9) == be32(radio.hpPackets.last(), 329)
                                 && be32(radio.hpPackets.last(), 13) == be32(radio.hpPackets.last(), 329); }),
          "ps: DDC0 and DDC1 tuned to the TX frequency while keyed");
    check(std::uint8_t(radio.hpPackets.last()[1443]) == 12 && std::uint8_t(radio.hpPackets.last()[1442]) == 31,
          "ps: feedback ADC0 at the PureSignal attenuation, ADC1 parked at 31 dB");
    check(!radio.txPackets.isEmpty() && std::uint8_t(radio.txPackets.last()[59]) == 12,
          "ps: TX-specific keyed ADC0 attenuation follows PureSignal");
    // No audio submitted: the DUC carries silence, which the status reports
    // as low drive so a quiet mic is not read as a PureSignal fault.
    check(spinUntil([&] { return psStatus.value(QStringLiteral("keyed")).toBool()
                                 && psStatus.value(QStringLiteral("lowDrive")).toBool(); }),
          "ps: silence while keyed reports low drive");
    backend.setKeying(false);
    check(spinUntil([&] { return (std::uint8_t(radio.rxPackets.last()[7]) & 0x01) == 0
                                 && std::uint8_t(radio.rxPackets.last()[1363]) == 0; }),
          "ps: unkey restores the receive-only DDC set");
    // ---- two-tone TUNE (Thetis 2TON): DSP-driven, PureSignal armed ----
    {
        const int rxBefore2t = radio.rxPackets.size();
        radio.ducPackets.clear();
        backend.setTuneMode(QStringLiteral("two_tone"));
        backend.setTune(true, -1);
        check(backend.txSessionState() == TxSessionState::Transmitting, "2tone: session transmitting");
        check(spinUntil([&] { return radio.ducPackets.size() >= 120; }, 3000), "2tone: DUC packets flow");
        // Two tones, not DC: I varies within a packet and Q is not zero.
        auto be24 = [](const QByteArray& p, int off) {
            int v = (int(std::uint8_t(p[off])) << 16) | (int(std::uint8_t(p[off + 1])) << 8) | int(std::uint8_t(p[off + 2]));
            if (v & 0x800000) v -= 0x1000000;
            return v;
        };
        bool varies = false, hasQ = false;
        for (int i = radio.ducPackets.size() - 1; i >= 0 && i >= radio.ducPackets.size() - 40 && !(varies && hasQ); --i) {
            const QByteArray& p = radio.ducPackets[i];
            int minI = 1 << 23, maxI = -(1 << 23);
            for (int s = 0; s < 240; ++s) {
                const int iv = be24(p, 4 + s * 6);
                const int qv = be24(p, 4 + s * 6 + 3);
                minI = std::min(minI, iv); maxI = std::max(maxI, iv);
                if (std::abs(qv) > 100'000) hasQ = true;
            }
            if (maxI - minI > 1'000'000) varies = true;
        }
        check(varies && hasQ, "2tone: the DUC carries a modulated two-tone signal, not a carrier");
        // The post-modulator generator has no sideband of its own; the backend
        // mirrors the tones on LSB so they land where LSB speech does (live
        // 2026-09-14 they sat above the dial on 40 m LSB).
        const int lsbSign = ducToneSign(radio.ducPackets, 40, {700.0, 1900.0});
        check(lsbSign != 0 && lsbSign == moxLsbSign,
              "2tone: on LSB the tones sit on the same side of the carrier as LSB speech");
        check(spinUntil([&] { return psStatus.value(QStringLiteral("keyed")).toBool()
                                     && psStatus.value(QStringLiteral("txPeak")).toDouble() > 0.5; }),
              "2tone: the DUC peak reaches full scale (0.49 + 0.49)");
        check(!psStatus.value(QStringLiteral("lowDrive")).toBool(), "2tone: not low drive");
        check(spinUntil([&] { return radio.rxPackets.size() > rxBefore2t
                                     && (std::uint8_t(radio.rxPackets.last()[7]) & 0x01) != 0
                                     && std::uint8_t(radio.rxPackets.last()[1363]) == 0x02; }),
              "2tone: PureSignal armed on the two-tone tune (DDC0 + synced DDC1)");
        backend.setTune(false);
        backend.setTuneMode(QStringLiteral("single_tone"));
        check(spinUntil([&] { return backend.txSessionState() == TxSessionState::Rx; }), "2tone: unkeyed");
        // USB: the same tones, mirrored to the upper side.
        backend.setSliceMode(0, QStringLiteral("USB"));
        radio.ducPackets.clear();
        backend.setTuneMode(QStringLiteral("two_tone"));
        backend.setTune(true, -1);
        check(spinUntil([&] { return radio.ducPackets.size() >= 120; }, 3000), "2tone usb: DUC packets flow");
        check(ducToneSign(radio.ducPackets, 40, {700.0, 1900.0}) == -lsbSign,
              "2tone: on USB the tones sit on the opposite side of the carrier");
        backend.setTune(false);
        backend.setTuneMode(QStringLiteral("single_tone"));
        check(spinUntil([&] { return backend.txSessionState() == TxSessionState::Rx; }), "2tone usb: unkeyed");
        backend.setSliceMode(0, QStringLiteral("LSB"));
    }
    backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("pureSignal"), 0,
                            QVariantMap{{QStringLiteral("enabled"), false}});
    check(!backend.pureSignalEnabled(), "ps: disabled again");

    // ---- diversity receive: the synced pair on ADC0/ADC1 while enabled ----
    {
        QVariantMap divStatus;
        QObject::connect(&backend, &AnanBackend::extensionResult, [&](quint64 id, const QVariant& v) {
            if (id == 0x44490001ULL) divStatus = v.toMap();
        });
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), true},
                                            {QStringLiteral("gainDb"), 3.0},
                                            {QStringLiteral("phaseDeg"), 90.0}});
        check(backend.diversityEnabled(), "div: enabled");
        check(spinUntil([&] {
                  const QByteArray& rx = radio.rxPackets.last();
                  return (std::uint8_t(rx[7]) & 0x01) != 0 && (std::uint8_t(rx[7]) & 0x04) == 0
                         && std::uint8_t(rx[1363]) == 0x02
                         && std::uint8_t(rx[17]) == 0 && std::uint8_t(rx[23]) == 1; }),
              "div: DDC0 (ADC0) streams with DDC1 (ADC1) synced in, DDC2 off");
        check(spinUntil([&] {
                  const QByteArray& hp = radio.hpPackets.last();
                  return hp.mid(9, 4) == hp.mid(17, 4) && hp.mid(13, 4) == hp.mid(17, 4)
                         && hp.mid(9, 4) != QByteArray(4, '\0'); }),
              "div: DDC0 and DDC1 tuned with the receiver");
        check(divStatus.value(QStringLiteral("enabled")).toBool()
                  && std::abs(divStatus.value(QStringLiteral("gainDb")).toDouble() - 3.0) < 1e-9
                  && std::abs(divStatus.value(QStringLiteral("phaseDeg")).toDouble() - 90.0) < 1e-9,
              "div: status carries gain and phase");
        backend.setSliceFrequency(0, 7'150'000.0);
        check(spinUntil([&] {
                  const QByteArray& hp = radio.hpPackets.last();
                  return hp.mid(9, 4) == hp.mid(17, 4) && hp.mid(13, 4) == hp.mid(17, 4); }),
              "div: a retune moves the pair with the receiver");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), false}});
        check(spinUntil([&] {
                  const QByteArray& rx = radio.rxPackets.last();
                  return (std::uint8_t(rx[7]) & 0x04) != 0 && (std::uint8_t(rx[7]) & 0x01) == 0
                         && std::uint8_t(rx[1363]) == 0; }),
              "div: disable restores the single DDC2 stream");
        backend.setSliceFrequency(0, 7'074'000.0);

        // Per band: the null belongs to the antennas on that band.
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), true},
                                            {QStringLiteral("gainDb"), -4.0},
                                            {QStringLiteral("phaseDeg"), 33.0}});
        backend.setSliceFrequency(0, 14'200'000.0);          // 20 m: no memory, carries 40 m's over
        check(backend.diversityEnabled()
                  && std::abs(divStatus.value(QStringLiteral("gainDb")).toDouble() + 4.0) < 1e-9,
              "div: a band without a memory keeps the current settings");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), false},
                                            {QStringLiteral("gainDb"), 9.0},
                                            {QStringLiteral("phaseDeg"), -120.0}});
        backend.setSliceFrequency(0, 7'074'000.0);           // back to 40 m
        check(backend.diversityEnabled()
                  && std::abs(divStatus.value(QStringLiteral("gainDb")).toDouble() + 4.0) < 1e-9
                  && std::abs(divStatus.value(QStringLiteral("phaseDeg")).toDouble() - 33.0) < 1e-9,
              "div: returning to 40 m recalls its null and its DIV state");
        backend.setSliceFrequency(0, 14'200'000.0);
        check(!backend.diversityEnabled()
                  && std::abs(divStatus.value(QStringLiteral("gainDb")).toDouble() - 9.0) < 1e-9,
              "div: 20 m recalls its own settings, DIV off there");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), false}});
        backend.setSliceFrequency(0, 7'074'000.0);
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0,
                                QVariantMap{{QStringLiteral("enabled"), false}});
        check(spinUntil([&] { return std::uint8_t(radio.rxPackets.last()[1363]) == 0; }),
              "div: off again on both bands");
    }

    // ---- host frequency calibration: Thetis' correction factor on every phase word ----
    {
        // Thetis "Correction Factor" 1.00000373 on KK68's 7000DLE = -3730 ppb.
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("freqcal.set_live"), 0, -3730);
        const double factor = Hl2FreqCal::scaleForPpb(-3730);
        check(std::abs(factor - 1.00000373) < 1e-9, "freqcal: -3730 ppb is Thetis' factor 1.00000373");
        const std::uint32_t expect = hzToPhaseWord(7'074'000ULL, factor);
        auto be32 = [](const QByteArray& b, int off) {
            return (std::uint32_t(std::uint8_t(b[off])) << 24) | (std::uint32_t(std::uint8_t(b[off + 1])) << 16)
                 | (std::uint32_t(std::uint8_t(b[off + 2])) << 8) | std::uint32_t(std::uint8_t(b[off + 3]));
        };
        check(spinUntil([&] { return be32(radio.hpPackets.last(), 9 + 4 * 2) == expect; }),
              "freqcal: DDC2's phase word carries the corrected frequency");
        check(be32(radio.hpPackets.last(), 329) == hzToPhaseWord(7'074'000ULL, factor),
              "freqcal: the DUC phase word is corrected the same way");
        check(backend.freqCalPpb() == -3730 && backend.capabilities().hostFrequencyCalibration
                  && backend.capabilities().frequencyCalibrationNamespace == QLatin1String("anan"),
              "freqcal: capability and namespace declared for the Radio Setup page");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("freqcal.set_live"), 0, 0);
        check(spinUntil([&] { return be32(radio.hpPackets.last(), 9 + 4 * 2) == hzToPhaseWord(7'074'000ULL, 1.0); }),
              "freqcal: 0 ppb restores the uncorrected phase word");
    }

    {
        // Hardware PTT input: the radio reports its PTT line in the status
        // packet (byte 4 bit 0) and waits for the host to key. Disabled by
        // default, debounced over three packets, keyed back through the
        // model's footswitch path (here: straight into setKeying).
        int hwEdges = 0;
        bool hwLast = false;
        QObject::connect(&backend, &IRadioBackend::hardwarePttChanged, [&](bool on) {
            ++hwEdges;
            hwLast = on;
            backend.setKeying(on, BackendKeyingSource::HardwarePtt);
        });
        std::uint32_t statusSeq = 1000;
        auto sendPtt = [&](bool ptt, int packets) {
            for (int i = 0; i < packets; ++i) {
                QByteArray status(60, 0);
                const std::uint32_t seq = statusSeq++;
                status[0] = char(seq >> 24); status[1] = char(seq >> 16); status[2] = char(seq >> 8); status[3] = char(seq);
                status[4] = ptt ? 0x01 : 0x00;
                radio.streams[0].writeDatagram(status, radio.clientAddress, radio.clientPort);
            }
            QDeadlineTimer window(60);
            while (!window.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        };
        auto pttBitOnWire = [&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) != 0; };

        check(backend.capabilities().hasHardwarePttInput && !backend.hardwarePttEnabled(),
              "hardware PTT: capability declared, input off by default");
        sendPtt(true, 5);
        check(hwEdges == 0 && !pttBitOnWire(), "hardware PTT: a press while disabled is ignored");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("hardwarePtt"), 0,
                                QVariantMap{{QStringLiteral("enabled"), true}});
        check(backend.hardwarePttEnabled() && hwEdges == 0,
              "hardware PTT: enabling while the line is still down does not key");
        sendPtt(false, 4);
        sendPtt(true, 1);
        check(hwEdges == 0, "hardware PTT: one packet is not a press (debounce)");
        sendPtt(true, 3);
        check(spinUntil([&] { return hwEdges == 1 && hwLast; }), "hardware PTT: three agreeing packets key");
        check(spinUntil(pttBitOnWire), "hardware PTT: PTT bit on the wire");
        sendPtt(false, 4);
        check(spinUntil([&] { return hwEdges == 2 && !hwLast; }), "hardware PTT: release unkeys");
        check(spinUntil([&] { return !pttBitOnWire(); }), "hardware PTT: PTT bit cleared on the wire");
        sendPtt(true, 4);
        check(spinUntil([&] { return hwEdges == 3 && hwLast; }), "hardware PTT: pressed again");
        backend.invokeExtension(QStringLiteral("anan"), QStringLiteral("hardwarePtt"), 0,
                                QVariantMap{{QStringLiteral("enabled"), false}});
        check(hwEdges == 4 && !hwLast && !backend.hardwarePttEnabled(),
              "hardware PTT: disabling while pressed releases the key");
        check(spinUntil([&] { return !pttBitOnWire(); }), "hardware PTT: wire follows the release");
        sendPtt(false, 4);
    }

    RestoredRadioState savedMultiRx;
    // Two hardware windows / eight host slices. All traffic stays on the
    // fake radio's loopback sockets; these checks cannot address hardware.
    {
        backend.invokeExtension("anan", "diversity", 0, QVariantMap{{"enabled", false}});
        backend.invokeExtension("anan", "pureSignal", 0, QVariantMap{{"enabled", false}});
        backend.setPanCenter("anan", 7'100'000.0, IRadioBackend::PanCenterIntent::Drag);
        backend.setSliceFrequency(0, 7'100'000.0);
        backend.setSliceMode(0, "LSB");
        check(backend.createPanadapter(), "multi RX: create second receiver window");
        backend.setSliceFrequency(4, 14'200'000.0);
        check(spinUntil([&] {
            return !radio.rxPackets.isEmpty() && std::uint8_t(radio.rxPackets.last()[7]) == 12
                && be32(radio.hpPackets.last(), 17) == hzToPhaseWord(7'100'000, 1.0)
                && be32(radio.hpPackets.last(), 21) == hzToPhaseWord(14'200'000, 1.0);
        }), "multi RX: DDC2 and DDC3 have independent on-wire frequencies");
        check((be32(radio.hpPackets.last(), 1432) & (1u << 12)) != 0,
              "multi RX: shared ADC0 preselector bypasses for different bands");
        check(!backend.createPanadapter(), "multi RX: third hardware window is refused");
        for (int i = 1; i <= 3; ++i) {
            check(backend.createSlice("anan", 7'100'000.0 + 1000.0 * i), "multi RX: add RX1 subsidiary");
            check(backend.createSlice("anan-rx2", 14'200'000.0 + 1000.0 * i), "multi RX: add RX2 subsidiary");
        }
        check(!backend.createSlice("anan", 7'100'000.0)
                  && !backend.createSlice("anan-rx2", 14'200'000.0),
              "multi RX: exactly four slices per window");
        backend.setSliceMode(1, "AM");
        backend.setSliceFilter(1, -2500, 2500);
        backend.setSliceAgc(1, "fast", -70);
        backend.setSliceNoiseBlanker(1, true, 71);
        backend.setSliceAudioGain(1, 32);
        backend.setSliceAudioPan(1, 0);
        backend.setSliceAudioMute(2, true);
        backend.setSliceFrequency(1, 7'110'000.0);
        backend.setActiveSlice(6);
        backend.setTxSlice(7);
        check(spinUntil([&] { return be32(radio.hpPackets.last(), 329) == hzToPhaseWord(14'203'000, 1.0); }),
              "multi RX: TX selection follows H without retuning RX1");
        const RestoredRadioState multi = backend.currentOperatingState();
        savedMultiRx = multi;
        {
            // The notch left by the tnf group is in the store, with its geometry.
            const QJsonArray notches = multi.extension.value("rxDsp").toObject().value("notches").toArray();
            check(notches.size() == 1
                      && notches[0].toObject().value("widthHz").toDouble() == 200.0
                      && notches[0].toObject().value("active").toBool(),
                  "tnf persist: the operating state carries the remaining notch");
        }
        const QJsonObject config = multi.extension.value("multiRx").toObject();
        const QJsonArray saved = config.value("slices").toArray();
        check(saved.size() == 7 && config.value("active").toInt() == 6 && config.value("txSlice").toInt() == 7,
              "multi RX: topology and independent active/TX selection persist");
        check(saved[0].toObject().value("mode").toString() == "AM"
                  && saved[0].toObject().value("threshold").toInt() == -70
                  && saved[0].toObject().value("nbLevel").toInt() == 71
                  && saved[0].toObject().value("pan").toInt() == 0
                  && saved[1].toObject().value("muted").toBool()
                  && multi.mode == "LSB" && multi.rfFrequencyHz == 7'100'000.0,
              "multi RX: subsidiary controls never overwrite primary receiver state");
        {
            auto fresh = std::make_unique<AnanBackend>();
            fresh->applyRestoredState(multi);
            const QJsonObject restored = fresh->currentOperatingState().extension.value("multiRx").toObject();
            check(restored.value("slices") == config.value("slices")
                      && restored.value("active") == config.value("active")
                      && restored.value("txSlice") == config.value("txSlice"),
                  "multi RX: all seven additional slice states restore exactly");
        }
        backend.setSliceFrequency(1, 21'200'000.0);
        check(backend.currentOperatingState().extension.value("multiRx").toObject()
                  .value("slices").toArray()[0].toObject().value("frequencyHz").toDouble() == 7'110'000.0,
              "multi RX: refuses a tune that would strand sibling slices outside their IQ window");
        backend.setPanBandwidth("anan-rx2", 96'000.0);
        backend.setPanCenter("anan-rx2", 14'220'000.0, IRadioBackend::PanCenterIntent::Range);
        backend.setSliceFrequency(4, 14'200'000.0);
        check(backend.currentOperatingState().extension.value("multiRx").toObject()
                  .value("rx2ViewHz").toDouble() == 14'220'000.0,
              "multi RX: tuning inside the capture window preserves the zoomed viewport");
        std::array<int, 8> perSliceAudio{};
        int secondSpectrum = 0, secondWaterfall = 0;
        const auto audioConnection = QObject::connect(&backend, &IRadioBackend::sliceAudioFrameReady,
            &backend, [&](int id, const QByteArray& pcm) {
                if (id >= 0 && id < 8 && !pcm.isEmpty()) { ++perSliceAudio[id]; }
            }, Qt::QueuedConnection);
        const auto spectrumConnection = QObject::connect(&backend, &IRadioBackend::spectrumFrameReady,
            &backend, [&](int pan, const QByteArray&) { if (pan == 1) { ++secondSpectrum; } }, Qt::QueuedConnection);
        const auto waterfallConnection = QObject::connect(&backend, &IRadioBackend::waterfallRowReady,
            &backend, [&](int pan, const QByteArray&) { if (pan == 1) { ++secondWaterfall; } }, Qt::QueuedConnection);
        for (std::uint32_t seq = 2000; seq < 2600; ++seq) {
            radio.sendIq(seq, false, 1);
            radio.sendIq(seq);
            if (seq % 10 == 0) { spinUntil([] { return false; }, 4); }
        }
        check(spinUntil([&] {
            return std::all_of(perSliceAudio.begin(), perSliceAudio.end(), [](int n) { return n > 0; });
        }), "multi RX: all eight independent demodulators produce per-slice audio");
        check(secondSpectrum > 0 && secondWaterfall > 0,
              "multi RX: second receiver publishes its own spectrum and waterfall");
        QObject::disconnect(audioConnection); QObject::disconnect(spectrumConnection); QObject::disconnect(waterfallConnection);
        // Audible mix follows slice mute/pan independently from the raw DAX taps.
        for (int id = 0; id < 8; ++id) { backend.setSliceAudioMute(id, id != 4); }
        backend.setSliceMode(4, "USB");
        backend.setSliceAudioGain(4, 50);
        backend.setSliceAudioPan(4, 0);
        double leftEnergy = 0.0, rightEnergy = 0.0;
        int mixedFrames = 0;
        const auto mixConnection = QObject::connect(&backend, &IRadioBackend::audioFrameReady,
            &backend, [&](const QByteArray& bytes) {
                ++mixedFrames;
                for (int offset = 0; offset + 2 * int(sizeof(float)) <= bytes.size(); offset += 2 * sizeof(float)) {
                    float pair[2];
                    std::memcpy(pair, bytes.constData() + offset, sizeof(pair));
                    leftEnergy += pair[0] * pair[0]; rightEnergy += pair[1] * pair[1];
                }
            }, Qt::QueuedConnection);
        for (std::uint32_t seq = 2600; seq < 3200; ++seq) {
            radio.sendIq(seq, false, 1); radio.sendIq(seq);
            if (seq % 10 == 0) { spinUntil([] { return false; }, 4); }
        }
        spinUntil([] { return false; }, 100);
        check(mixedFrames > 0 && leftEnergy > 1.e-8 && rightEnergy < 1.e-12,
              "multi RX: RX2 remains audible with RX1 muted and obeys its own left pan");
        backend.setSliceAudioMute(4, true);
        spinUntil([] { return false; }, 50); // drain notifications made before mute
        leftEnergy = rightEnergy = 0.0; mixedFrames = 0;
        for (std::uint32_t seq = 3200; seq < 3400; ++seq) {
            radio.sendIq(seq, false, 1); radio.sendIq(seq);
            if (seq % 10 == 0) { spinUntil([] { return false; }, 4); }
        }
        spinUntil([] { return false; }, 100);
        check(mixedFrames > 0 && leftEnergy == 0.0 && rightEnergy == 0.0,
              "multi RX: muting every slice silences the speaker mix");
        QObject::disconnect(mixConnection);
        backend.setSliceAudioMute(0, false);
        backend.setTuneMode("two_tone");
        backend.setTune(true, 1);
        check(backend.txSessionState() == TxSessionState::Transmitting
                  && spinUntil([&] {
                      return (std::uint8_t(radio.hpPackets.last()[4]) & 2) != 0
                          && be32(radio.hpPackets.last(), 329) == hzToPhaseWord(14'203'000, 1.0);
                  }), "multi RX: explicit two-tone TX uses the selected RX2 subsidiary on loopback");
        backend.setTune(false);
        check(backend.removeSlice(7), "multi RX: selected TX subsidiary can be removed while idle");
        check(backend.currentOperatingState().extension.value("multiRx").toObject().value("txSlice").toInt() == 0,
              "multi RX: removing TX subsidiary safely selects the primary transmitter");
        check(backend.removePanadapter("anan-rx2"), "multi RX: remove RX2 and all its slices");
        for (int id = 1; id < 4; ++id) { check(backend.removeSlice(id), "multi RX: remove RX1 subsidiary"); }
        check(spinUntil([&] { return std::uint8_t(radio.rxPackets.last()[7]) == 4; }),
              "multi RX: teardown returns to exactly the primary DDC");
    }

    // Network diagnostics: the client's per-second window reaches RadioModel
    // through linkStatsUpdated, so the status bar is not stuck at "Off".
    {
        QList<IRadioBackend::LinkStats> ticks;
        const auto linkConn = QObject::connect(&backend, &IRadioBackend::linkStatsUpdated,
            [&](const IRadioBackend::LinkStats& s) { ticks.append(s); });
        auto feed = [&](std::uint32_t first, std::uint32_t last) {
            for (std::uint32_t seq = first; seq <= last; ++seq) {
                radio.sendIq(seq);
                spinUntil([] { return false; }, 40);
            }
        };
        feed(5000, 5030);   // settles the tracker after the earlier jumps
        check(!ticks.isEmpty() && ticks.last().reported && ticks.last().alive,
              "link stats: published once a second, reported and alive while IQ flows");
        const IRadioBackend::LinkStats before = backend.linkStats();
        check(before.reported && before.rxPackets > 0
                  && before.gapMs >= 0 && before.gapMaxMs >= before.gapMs
                  && before.txBytes > 0 && !before.localEndpoint.isEmpty(),
              "link stats: packets, delivery gap, TX bytes and endpoint");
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
                  && std::abs(before.tx.nominalPacketsPerSecond - 800.0) < 1e-6
                  && before.tx.packets > 0 && before.tx.sendFailures == 0,
              "link stats: TX path measured, unkeyed, 800/s nominal, earlier DUC packets counted");
        feed(5036, 5070);   // five DDC frames lost on the wire
        const IRadioBackend::LinkStats after = backend.linkStats();
        check(after.rxPacketsLost - before.rxPacketsLost == 5 && after.rxPackets > before.rxPackets,
              "link stats: a five-frame sequence gap counts as five lost",
              std::to_string(after.rxPacketsLost - before.rxPacketsLost));
        auto findStream = [](const IRadioBackend::LinkStats& s, const QString& name) {
            for (const auto& st : s.streams)
                if (st.name == name) return st;
            return IRadioBackend::LinkStream{};
        };
        const auto ddcBefore = findStream(before, QStringLiteral("DDC2 IQ"));
        const auto ddcAfter = findStream(after, QStringLiteral("DDC2 IQ"));
        check(ddcAfter.packets > ddcBefore.packets && ddcAfter.bytes > ddcBefore.bytes
                  && ddcAfter.lost - ddcBefore.lost == 5,
              "link stats: DDC2 IQ stream carries its own packets, bytes and the five lost",
              std::to_string(ddcAfter.lost - ddcBefore.lost));
        check(!findStream(after, QStringLiteral("Status")).name.isEmpty()
                  && findStream(after, QStringLiteral("Status")).lost >= 0,
              "link stats: status channel listed with sequence-gap loss");
        ticks.clear();
        spinUntil([&] { return ticks.size() >= 2; }, 3000);
        check(ticks.size() >= 2 && !ticks.last().alive, "link stats: a silent stream reads not alive");

        // Keyed: the TX pacer's live rate reaches the snapshot. No PC audio is
        // fed here, so every MOX packet is silence-padded.
        const quint64 silenceBefore = backend.linkStats().tx.silencePadded;
        backend.setKeying(true);
        ticks.clear();
        spinUntil([&] { return ticks.size() >= 3; }, 5000);
        const IRadioBackend::LinkStats::TxPath keyedTx =
            ticks.isEmpty() ? IRadioBackend::LinkStats::TxPath{} : ticks.last().tx;
        check(keyedTx.keyed && keyedTx.packetsPerSecond > 400.0 && keyedTx.packetsPerSecond < 1000.0
                  && keyedTx.worstLateUs >= 0,
              "link stats: keyed TX reports a live DUC packet rate near 800/s and its lateness",
              std::to_string(keyedTx.packetsPerSecond));
        check(keyedTx.silencePadded > silenceBefore && keyedTx.silencePaddedPerSecond > 0.0,
              "link stats: MOX with no TX audio counts silence-padded packets");
        backend.setKeying(false);
        check(backend.txSessionState() == TxSessionState::Rx, "link stats: unkeyed after the TX check");
        QObject::disconnect(linkConn);
    }

    int disconnectedSignals = 0;
    QObject::connect(&backend, &IRadioBackend::disconnected, [&] { ++disconnectedSignals; });
    const int hpStop = radio.hpPackets.size();
    backend.disconnectRadio();
    check(disconnectedSignals == 1 && !backend.isConnected(), "disconnect: signalled");
    check(!backend.linkStats().reported, "link stats: not reported after disconnect");
    check(spinUntil([&] { return radio.hpPackets.size() > hpStop; })
              && (std::uint8_t(radio.hpPackets.last()[4]) & 0x01) == 0,
          "disconnect: run=0 frame reached the radio");

    {
        auto restoredOwner = std::make_unique<AnanBackend>();
        AnanBackend& restoredRx = *restoredOwner;
        restoredRx.applyRestoredState(savedMultiRx);
        QStringList firstPans;
        int restoredSlices = 0;
        QObject::connect(&restoredRx, &IRadioBackend::panCenterBandwidthChanged,
            &restoredRx, [&](const QString& pan, double, double) {
                if (!firstPans.contains(pan)) { firstPans.append(pan); }
            });
        QObject::connect(&restoredRx, &IRadioBackend::sliceChanged,
            &restoredRx, [&](int, const SliceDelta& delta) { if (delta.inUse.value_or(false)) { ++restoredSlices; } });
        int restoredNotches = 0;
        double restoredNotchWidth = 0.0;
        QObject::connect(&restoredRx, &IRadioBackend::notchChanged,
            &restoredRx, [&](int, const NotchDelta& delta) { ++restoredNotches; restoredNotchWidth = delta.widthHz.value_or(0.0); });
        radio.hpPackets.clear(); radio.rxPackets.clear();
        restoredRx.connectRadio(request);
        check(spinUntil([&] { return !radio.hpPackets.isEmpty(); }), "multi restore: startup reaches fake radio");
        check((std::uint8_t(radio.hpPackets.last()[4]) & 2) == 0,
              "multi restore: saved TX selection never restores active transmission");
        radio.sendIq(1);
        check(spinUntil([&] { return restoredRx.isConnected() && restoredSlices == 8; }),
              "multi restore: all eight saved slices are published on reconnect");
        check(firstPans == QStringList{"anan", "anan-rx2"},
              "multi restore: primary pan is registered first so spectrum indices cannot swap");
        check(std::uint8_t(radio.rxPackets.last()[7]) == 12,
              "multi restore: both saved hardware windows enabled on first connection");
        check(restoredNotches == 1 && restoredNotchWidth == 200.0,
              "tnf persist: the remembered notch is reported to the GUI after the connect");
        check(restoredRx.appliedNotchCount(0) == 1 && restoredRx.appliedNotchCount(4) == 1,
              "tnf persist: WDSP holds it on both receiver windows");
        restoredRx.disconnectRadio();
    }

    // Regression: restored DIV must own a tuned ADC0/ADC1 pair from the
    // first packet and again after PS lends that pair to TX. Previously
    // start() overwrote the pre-connect diversity setup with a DDC2-only
    // state; PS unkey then enabled DDC0/1 at zero Hz (silent RX until restart).
    {
        int restoredAudioFrames = 0;
        auto restoredDivOwner = std::make_unique<AnanBackend>();
        AnanBackend& restoredDiv = *restoredDivOwner;
        RestoredRadioState state;
        state.rfFrequencyHz = 7'100'000.0;
        state.mode = QStringLiteral("LSB");
        state.filterLowHz = -3000;
        state.filterHighHz = -100;
        state.sampleRateHz = 384'000;
        state.extension.insert(QStringLiteral("diversity"),
            QJsonObject{{QStringLiteral("enabled"), true},
                        {QStringLiteral("gainDb"), 3.5},
                        {QStringLiteral("phaseDeg"), -18.0}});
        state.extension.insert(QStringLiteral("pureSignal"),
            QJsonObject{{QStringLiteral("enabled"), true}});
        restoredDiv.applyRestoredState(state);
        // The panels only learn restored diversity/PS state from the status
        // maps; connect must publish both (their queries predate the backend).
        QVariantMap restoredDivStatus;
        QVariantMap restoredPsStatus;
        QObject::connect(&restoredDiv, &AnanBackend::extensionResult,
                         [&](quint64 id, const QVariant& v) {
            if (id == 0x44490001) restoredDivStatus = v.toMap();   // kDiversityStatusRequestId
            if (id == 0x50530001) restoredPsStatus = v.toMap();    // kPureSignalStatusRequestId
        });
        radio.rxPackets.clear();
        radio.hpPackets.clear();
        RadioConnectRequest divRequest = request;
        divRequest.serial = QStringLiteral("ANAN-PS-DIV-RESTORE");
        restoredDiv.connectRadio(divRequest);
        check(spinUntil([&] { return !radio.rxPackets.isEmpty() && !radio.hpPackets.isEmpty(); }),
              "restored div: startup packets received");
        const auto pairRestored = [&] {
            if (radio.rxPackets.isEmpty() || radio.hpPackets.isEmpty()) { return false; }
            const QByteArray& rx = radio.rxPackets.last();
            const QByteArray& hp = radio.hpPackets.last();
            const std::uint32_t expected = hzToPhaseWord(7'100'000, 1.0);
            return std::uint8_t(rx[7]) == 1 && std::uint8_t(rx[1363]) == 2
                && std::uint8_t(rx[17]) == 0 && std::uint8_t(rx[23]) == 1
                && std::uint8_t(rx[18]) == 1 && std::uint8_t(rx[19]) == 128
                && std::uint8_t(rx[24]) == 1 && std::uint8_t(rx[25]) == 128
                && be32(hp, 9) == expected && be32(hp, 13) == expected
                && (std::uint8_t(hp[4]) & 2) == 0;
        };
        check(pairRestored(), "restored div: startup enables ADC0/ADC1 at the saved RX frequency and rate");
        radio.sendIq(1, true);
        check(spinUntil([&] { return restoredDiv.isConnected(); }, 500),
              "restored div: first pair frame promotes the connection without DDC2");
        // Let the old implementation continue so the original post-PS fault
        // is exposed as well as the startup fault; fixed code never needs this.
        if (!restoredDiv.isConnected()) {
            radio.sendIq(1);
            spinUntil([&] { return restoredDiv.isConnected(); });
        }
        check(restoredDivStatus.value(QStringLiteral("enabled")).toBool()
                  && qFuzzyCompare(restoredDivStatus.value(QStringLiteral("gainDb")).toDouble(), 3.5)
                  && qFuzzyCompare(restoredDivStatus.value(QStringLiteral("phaseDeg")).toDouble(), -18.0),
              "restored div: connect publishes the restored diversity status for the DIV button and panel");
        check(restoredPsStatus.value(QStringLiteral("enabled")).toBool(),
              "restored div: connect publishes the restored PureSignal status for the PS button");
        check(restoredDiv.createPanadapter(), "restored div: second receiver can coexist with diversity");
        restoredDiv.setSliceFrequency(4, 14'200'000.0);
        const auto pairAndSecondRestored = [&] {
            if (radio.rxPackets.isEmpty() || radio.hpPackets.isEmpty()) { return false; }
            const QByteArray& rx = radio.rxPackets.last();
            const QByteArray& hp = radio.hpPackets.last();
            return std::uint8_t(rx[7]) == 9 && std::uint8_t(rx[1363]) == 2
                && std::uint8_t(rx[23]) == 1
                && be32(hp, 9) == hzToPhaseWord(7'100'000, 1.0)
                && be32(hp, 13) == hzToPhaseWord(7'100'000, 1.0)
                && be32(hp, 21) == hzToPhaseWord(14'200'000, 1.0)
                && (std::uint8_t(hp[4]) & 2) == 0;
        };
        check(spinUntil(pairAndSecondRestored), "restored div: pair and second DDC coexist before TX");
        for (int cycle = 0; cycle < 2; ++cycle) {
            if (cycle == 1) { restoredDiv.setTxSlice(4); }
            restoredDiv.setTuneMode(QStringLiteral("two_tone"));
            restoredDiv.setTune(true, 1);
            check(restoredDiv.txSessionState() == TxSessionState::Transmitting,
                  "restored div: two-tone session starts on the loopback fake radio");
            check(spinUntil([&] {
                return std::uint8_t(radio.rxPackets.last()[23]) == 2
                    && (std::uint8_t(radio.hpPackets.last()[4]) & 2) != 0;
            }), "restored div: PS temporarily owns the feedback/reference pair");
            if (cycle == 1) {
                const QByteArray& hp = radio.hpPackets.last();
                const std::uint32_t txWord = hzToPhaseWord(14'200'000, 1.0);
                check(be32(hp, 9) == txWord && be32(hp, 13) == txWord
                          && (be32(hp, 1432) & (1u << 12)) != 0,
                      "restored div: cross-band PS pair follows selected RX2 TX with BPF bypass");
            }
            check(!restoredDiv.removePanadapter("anan-rx2"), "restored div: keyed topology changes are refused");
            restoredDiv.setTune(false);
            check(spinUntil(pairAndSecondRestored, 500),
                  "restored div: PS unkey restores the tuned diversity pair, not zero-Hz receivers");
        }
        QObject::connect(&restoredDiv, &IRadioBackend::audioFrameReady, &restoredDiv,
                         [&](const QByteArray&) { ++restoredAudioFrames; }, Qt::QueuedConnection);
        for (std::uint32_t seq = 2; seq < 302; ++seq) {
            radio.sendIq(seq, true);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }
        check(spinUntil([&] { return restoredAudioFrames > 0; }),
              "restored div: pair IQ produces receive audio after PS unkey");
        restoredDiv.disconnectRadio();
    }

    std::printf("\n%s\n", g_failed == 0 ? "All tests passed."
                                        : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
