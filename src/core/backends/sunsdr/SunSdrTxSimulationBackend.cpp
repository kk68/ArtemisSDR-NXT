#include "SunSdrTxSimulationBackend.h"
#include "models/BandDefs.h"

#include <QJsonObject>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR::sunsdr {

bool SunSdrTxSimulationBackend::OfflineTransport::submit(
    const TxCommandDatagram& datagram)
{
    if (datagram.bytes.empty()) {
        return false;
    }
    commands.push_back(datagram);
    return true;
}

SunSdrTxSimulationBackend::Runtime::Runtime(
    SunSdrTxDsp& dsp, SunSdrTxPacketPacer& pacer, QTimer& timer)
    : m_dsp(dsp)
    , m_pacer(pacer)
    , m_timer(timer)
{
}

bool SunSdrTxSimulationBackend::Runtime::prepareAndFlush()
{
    m_timer.stop();
    m_pacer.reset();
    m_admitted = false;
    return m_dsp.beginSession();
}

bool SunSdrTxSimulationBackend::Runtime::beginZeroIqReadiness()
{
    SunSdrTxPacketPacer::Packet zero{};
    m_pacer.start(SunSdrTxPacketPacer::Clock::now());
    if (!m_pacer.enqueue(zero) || !m_pacer.enqueue(zero)) {
        return false;
    }
    m_timer.start();
    return true;
}

bool SunSdrTxSimulationBackend::Runtime::admitModulatedIq()
{
    m_admitted = true;
    return true;
}

bool SunSdrTxSimulationBackend::Runtime::stopDrainAndFlush() noexcept
{
    m_admitted = false;
    m_timer.stop();
    m_dsp.endSession();
    m_pacer.reset();
    return true;
}

SunSdrTxSimulationBackend::SunSdrTxSimulationBackend(QObject* parent)
    : IRadioBackend(parent)
    , m_runtime(m_dsp, m_pacer, m_paceTimer)
    , m_controller(m_transport, m_runtime)
{
    m_paceTimer.setTimerType(Qt::PreciseTimer);
    m_paceTimer.setInterval(1);
    connect(&m_paceTimer, &QTimer::timeout, this,
            &SunSdrTxSimulationBackend::drainDuePackets);
    m_cwHangTimer.setSingleShot(true);
    connect(&m_cwHangTimer, &QTimer::timeout, this, [this]() {
        if (m_cwAutoKeyed && !m_cwKeyDown) {
            m_controller.requestSimulationIntent(TxIntentSource::Cw, false,
                                                  sessionPlan());
            m_cwAutoKeyed = false;
            m_cwEnvelope = 0.0;
            publishTxState(m_controller.state() == TxSessionState::Transmitting,
                           m_tuning);
        }
    });
    m_dsp.setPacketHandler([this](std::span<const std::complex<float>> packet) {
        SunSdrTxPacketPacer::Packet owned{};
        std::copy(packet.begin(), packet.end(), owned.begin());
        if (!m_pacer.enqueue(owned)) {
            m_controller.onUnderrun();
            m_tuning = false;
            publishTxState(false, false);
        }
    });
}

SunSdrTxSimulationBackend::~SunSdrTxSimulationBackend()
{
    m_controller.onShutdown();
}

QString SunSdrTxSimulationBackend::familyName()
{
    return QStringLiteral("sunsdr-tx-sim");
}

QString SunSdrTxSimulationBackend::modelName()
{
    return QStringLiteral("SunSDR2 DX TX Simulation");
}

QString SunSdrTxSimulationBackend::serial()
{
    return QStringLiteral("SUNSDR-TX-SIM-OFFLINE");
}

RadioCapabilities SunSdrTxSimulationBackend::capabilities() const
{
    RadioCapabilities caps;
    caps.family = familyName();
    caps.manufacturer = QStringLiteral("ArtemisSDR-NXT");
    caps.model = modelName();
    caps.maxSlices = 1;
    caps.maxPanadapters = 1;
    caps.sampleRatesHz = {312500};
    caps.tuningMinHz = 1'800'000.0;
    caps.tuningMaxHz = 54'000'000.0;
    caps.canTransmit = true;
    caps.txPowerMaxWatts = 0.0;
    caps.hostModulates = true;
    caps.takesTxAudioOverSeam = true;
    caps.hasSelectableMicInputs = false;
    caps.hasTxFilterControls = true;
    caps.hasTuner = false;
    caps.hasAmplifier = false;
    caps.hasRadioSideDsp = false;
    caps.hasProfiles = false;
    caps.hasMultiClientSessions = false;
    caps.radioOwnsDbmScale = false;
    caps.extensionNamespaces = {QStringLiteral("sunsdr.txSimulation")};
    caps.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::Tuning
        | RadioCapabilities::ClientSettingsDomain::TxSetpoints
        | RadioCapabilities::ClientSettingsDomain::Cw;
    return caps;
}

void SunSdrTxSimulationBackend::applyRestoredState(const RestoredRadioState& state)
{
    m_frequencyHz = 14'200'000.0;
    m_mode = QStringLiteral("USB");
    m_filterLow = 100;
    m_filterHigh = 3000;
    m_txFilterLowCut = 100;
    m_txFilterHighCut = 3000;
    m_txPowerPercent = 1;
    m_tunePowerPercent = 1;
    m_micGain = 50;
    m_monitorLevel = 0;
    m_monitorEnabled = false;
    m_processorEnabled = false;
    m_processorLevel = 0;
    m_txAntenna = HfTxAntenna::A2;
    m_externalPaEnabled = false;
    m_bandSettings.clear();

    if (state.rfFrequencyHz >= 1'800'000.0 && state.rfFrequencyHz <= 54'000'000.0) {
        m_frequencyHz = state.rfFrequencyHz;
    }
    const QJsonObject txSetpoints =
        state.extension.value(QStringLiteral("txSetpoints")).toObject();
    const QJsonObject bands = txSetpoints.value(QStringLiteral("bands")).toObject();
    for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
        const QString key = it.key();
        bool knownBand = key == QLatin1String("GEN");
        for (const BandDef& band : kBands) {
            if (key == QLatin1String(band.name)) {
                knownBand = true;
                break;
            }
        }
        if (!knownBand || !it.value().isObject()) {
            continue;
        }
        const QJsonObject object = it.value().toObject();
        TxBandState restored;
        SunSdrTxMode parsedMode{};
        const QString mode = object.value(QStringLiteral("mode")).toString();
        if (!mode.isEmpty() && parseMode(mode, parsedMode)) {
            restored.mode = mode.trimmed().toUpper();
        }
        restored.drivePercent = std::clamp(
            object.value(QStringLiteral("drivePercent")).toInt(1), 0, 100);
        restored.tunePercent = std::clamp(
            object.value(QStringLiteral("tunePercent")).toInt(1), 0, 100);
        const int lowHz = object.value(QStringLiteral("filterLowHz")).toInt(100);
        const int highHz = object.value(QStringLiteral("filterHighHz")).toInt(3000);
        if (lowHz < highHz && lowHz >= -12'000 && highHz <= 12'000) {
            restored.filterLowHz = lowHz;
            restored.filterHighHz = highHz;
        }
        restored.micGain = std::clamp(
            object.value(QStringLiteral("micGain")).toInt(50), 0, 100);
        restored.monitorLevel = std::clamp(
            object.value(QStringLiteral("monitorLevel")).toInt(0), 0, 100);
        restored.monitorEnabled =
            object.value(QStringLiteral("monitorEnabled")).toBool(false);
        restored.processorEnabled =
            object.value(QStringLiteral("processorEnabled")).toBool(false);
        restored.processorLevel = std::clamp(
            object.value(QStringLiteral("processorLevel")).toInt(0), 0, 100);
        const QString antenna = object.value(QStringLiteral("antenna")).toString();
        if (antenna == QLatin1String("A3")) {
            restored.antenna = HfTxAntenna::A3;
        } else if (antenna == QLatin1String("DIRECT_DAC")) {
            restored.antenna = HfTxAntenna::DirectDac;
        }
        restored.externalPaEnabled =
            object.value(QStringLiteral("externalPaEnabled")).toBool(false);
        m_bandSettings.insert(key, restored);
    }
    m_currentBandKey = bandKeyForHz(m_frequencyHz);
    restoreBandState(m_currentBandKey);
}

RestoredRadioState SunSdrTxSimulationBackend::currentOperatingState() const
{
    RestoredRadioState state;
    state.rfFrequencyHz = m_frequencyHz;
    state.mode = m_mode;
    QHash<QString, TxBandState> captured = m_bandSettings;
    TxBandState current;
    current.mode = m_mode;
    current.drivePercent = m_txPowerPercent;
    current.tunePercent = m_tunePowerPercent;
    current.filterLowHz = m_txFilterLowCut;
    current.filterHighHz = m_txFilterHighCut;
    current.micGain = m_micGain;
    current.monitorLevel = m_monitorLevel;
    current.monitorEnabled = m_monitorEnabled;
    current.processorEnabled = m_processorEnabled;
    current.processorLevel = m_processorLevel;
    current.antenna = m_txAntenna;
    current.externalPaEnabled = m_externalPaEnabled;
    captured.insert(m_currentBandKey, current);

    QJsonObject bands;
    for (auto it = captured.constBegin(); it != captured.constEnd(); ++it) {
        const TxBandState& value = it.value();
        const QString antenna = value.antenna == HfTxAntenna::A3
            ? QStringLiteral("A3")
            : value.antenna == HfTxAntenna::DirectDac
                ? QStringLiteral("DIRECT_DAC") : QStringLiteral("A2");
        bands.insert(it.key(), QJsonObject{
            {QStringLiteral("mode"), value.mode},
            {QStringLiteral("drivePercent"), value.drivePercent},
            {QStringLiteral("tunePercent"), value.tunePercent},
            {QStringLiteral("filterLowHz"), value.filterLowHz},
            {QStringLiteral("filterHighHz"), value.filterHighHz},
            {QStringLiteral("micGain"), value.micGain},
            {QStringLiteral("monitorEnabled"), value.monitorEnabled},
            {QStringLiteral("monitorLevel"), value.monitorLevel},
            {QStringLiteral("processorEnabled"), value.processorEnabled},
            {QStringLiteral("processorLevel"), value.processorLevel},
            {QStringLiteral("antenna"), antenna},
            {QStringLiteral("externalPaEnabled"), value.externalPaEnabled},
        });
    }
    state.extensionSchemaVersion = 1;
    state.extension.insert(QStringLiteral("txSetpoints"),
                           QJsonObject{{QStringLiteral("bands"), bands}});
    return state;
}

void SunSdrTxSimulationBackend::connectRadio(const RadioConnectRequest& request)
{
    Q_UNUSED(request);
    if (m_connected) {
        return;
    }
    SunSdrTxMode mode = SunSdrTxMode::Usb;
    (void)parseMode(m_mode, mode);
    std::string error;
    if (!m_dsp.configure(mode,
                         effectiveTxFilter(mode, m_txFilterLowCut,
                                           m_txFilterHighCut), &error)) {
        emit connectionError(QString::fromStdString(error));
        return;
    }
    m_dsp.setMicrophoneGain(micGainLinear(m_micGain));
    m_dsp.setProcessor(m_processorEnabled,
                       static_cast<double>(m_processorLevel) * 0.2);
    m_connected = true;
    emit connected();
    emit capabilitiesChanged();
    publishInitialState();
}

void SunSdrTxSimulationBackend::disconnectRadio()
{
    if (!m_connected) {
        return;
    }
    m_controller.onDisconnect();
    m_cwHangTimer.stop();
    m_cwKeyDown = false;
    m_cwAutoKeyed = false;
    m_cwEnvelope = 0.0;
    publishTxState(false, false);
    m_connected = false;
    emit sliceRemoved(kSliceId);
    emit disconnected();
}

void SunSdrTxSimulationBackend::setSliceFrequency(int sliceId, double hz)
{
    if (!m_connected || sliceId != kSliceId || !std::isfinite(hz)
        || hz < capabilities().tuningMinHz || hz > capabilities().tuningMaxHz) {
        return;
    }
    captureBandState();
    m_frequencyHz = hz;
    const QString bandKey = bandKeyForHz(hz);
    if (bandKey != m_currentBandKey) {
        m_currentBandKey = bandKey;
        restoreBandState(m_currentBandKey);
    }
    SliceDelta delta;
    delta.frequency = hz / 1.0e6;
    delta.mode = m_mode;
    delta.filterLow = m_filterLow;
    delta.filterHigh = m_filterHigh;
    emit sliceChanged(kSliceId, delta);
    TransmitDelta tx;
    tx.rfPower = m_txPowerPercent;
    tx.tunePower = m_tunePowerPercent;
    tx.txFilterLow = m_txFilterLowCut;
    tx.txFilterHigh = m_txFilterHighCut;
    emit transmitChanged(tx);
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setSliceMode(int sliceId, const QString& modeText)
{
    SunSdrTxMode mode{};
    if (!m_connected || sliceId != kSliceId || !parseMode(modeText, mode)) {
        return;
    }
    const SunSdrTxFilter filter = SunSdrTxDsp::defaultFilter(mode);
    if (!m_dsp.setMode(mode, filter)) {
        return;
    }
    m_mode = modeText.trimmed().toUpper();
    m_filterLow = static_cast<int>(filter.lowHz);
    m_filterHigh = static_cast<int>(filter.highHz);
    m_txFilterLowCut = (mode == SunSdrTxMode::Am || mode == SunSdrTxMode::Dsb)
        ? 0 : static_cast<int>(std::min(std::abs(filter.lowHz),
                                       std::abs(filter.highHz)));
    m_txFilterHighCut = static_cast<int>(std::max(std::abs(filter.lowHz),
                                                 std::abs(filter.highHz)));
    SliceDelta delta;
    delta.mode = m_mode;
    delta.filterLow = m_filterLow;
    delta.filterHigh = m_filterHigh;
    emit sliceChanged(kSliceId, delta);
    TransmitDelta tx;
    tx.txFilterLow = m_txFilterLowCut;
    tx.txFilterHigh = m_txFilterHighCut;
    emit transmitChanged(tx);
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    if (m_connected && sliceId == kSliceId) {
        setTxFilter(lowHz, highHz);
    }
}

void SunSdrTxSimulationBackend::setSliceAgc(int sliceId, const QString& mode,
                                             int thresholdDb)
{
    if (!m_connected || sliceId != kSliceId) {
        return;
    }
    SliceDelta delta;
    delta.agcMode = mode;
    delta.agcThreshold = std::clamp(thresholdDb, 0, 100);
    emit sliceChanged(kSliceId, delta);
}

void SunSdrTxSimulationBackend::setPanCenter(
    const QString& panId, double hz, PanCenterIntent intent)
{
    Q_UNUSED(intent);
    if (panId == QLatin1String(kPanId)) {
        setSliceFrequency(kSliceId, hz);
    }
}

void SunSdrTxSimulationBackend::setKeying(bool key)
{
    setKeying(key, BackendKeyingSource::UiMox);
}

void SunSdrTxSimulationBackend::setKeying(bool key, BackendKeyingSource source)
{
    if (!m_connected && key) {
        return;
    }
    if (key && m_controller.state() == TxSessionState::Rx) {
        m_micFill = 0;
    }
    if (m_controller.requestSimulationIntent(intentSource(source), key,
                                              sessionPlan())) {
        publishTxState(m_controller.state() == TxSessionState::Transmitting,
                       m_tuning);
    }
}

void SunSdrTxSimulationBackend::setCwKeying(
    bool down, bool breakIn, int breakInDelayMs)
{
    SunSdrTxMode mode{};
    const bool cwMode = parseMode(m_mode, mode)
        && (mode == SunSdrTxMode::Cwl || mode == SunSdrTxMode::Cwu);
    if (down && (!m_connected || !cwMode)) {
        return;
    }
    m_cwHangTimer.stop();
    m_cwKeyDown = down;
    if (down) {
        if (breakIn && m_controller.state() == TxSessionState::Rx) {
            m_micFill = 0;
            m_cwAutoKeyed = m_controller.requestSimulationIntent(
                TxIntentSource::Cw, true, sessionPlan());
        }
        if (m_controller.state() == TxSessionState::Transmitting) {
            queueCwPackets();
        }
    } else if (m_cwAutoKeyed) {
        constexpr int kEnvelopeReleaseMs = 6;
        m_cwHangTimer.start(std::max(kEnvelopeReleaseMs,
                                     std::clamp(breakInDelayMs, 0, 2000)));
    }
    publishTxState(m_controller.state() == TxSessionState::Transmitting,
                   m_tuning);
}

void SunSdrTxSimulationBackend::setTune(bool on, int tunePowerPercent)
{
    if (tunePowerPercent >= 0) {
        m_tunePowerPercent = std::clamp(tunePowerPercent, 0, 100);
        captureBandState();
        emit operatingStateChanged();
    }
    const bool wasTransmitting =
        m_controller.state() == TxSessionState::Transmitting;
    if (on && !wasTransmitting) {
        m_micFill = 0;
    }
    m_tuning = on;
    if (!m_controller.requestSimulationIntent(TxIntentSource::Tune, on,
                                              sessionPlan())) {
        m_tuning = false;
    }
    if (wasTransmitting
        && m_controller.state() == TxSessionState::Transmitting) {
        const int activeDrive = m_tuning ? m_tunePowerPercent : m_txPowerPercent;
        if (!m_controller.updateSimulationDrive(driveByte(activeDrive))) {
            m_tuning = false;
        }
    }
    if (m_tuning) {
        queueTunePackets();
    } else if (m_cwKeyDown || m_cwEnvelope > 0.0) {
        queueCwPackets();
    }
    publishTxState(m_controller.state() == TxSessionState::Transmitting,
                   m_tuning);
}

void SunSdrTxSimulationBackend::setTxPower(int percent)
{
    m_txPowerPercent = std::clamp(percent, 0, 100);
    TransmitDelta delta;
    delta.rfPower = m_txPowerPercent;
    emit transmitChanged(delta);
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setTxFilter(int lowHz, int highHz)
{
    SunSdrTxMode mode{};
    if (lowHz < 0 || lowHz >= highHz || highHz > 12'000
        || !parseMode(m_mode, mode)
        || !m_dsp.setMode(mode, effectiveTxFilter(mode, lowHz, highHz))) {
        return;
    }
    m_txFilterLowCut = lowHz;
    m_txFilterHighCut = highHz;
    TransmitDelta delta;
    delta.txFilterLow = lowHz;
    delta.txFilterHigh = highHz;
    emit transmitChanged(delta);
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setMicGain(int level)
{
    m_micGain = std::clamp(level, 0, 100);
    m_dsp.setMicrophoneGain(micGainLinear(m_micGain));
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setTxMonitor(bool on, int level)
{
    m_monitorEnabled = on;
    m_monitorLevel = std::clamp(level, 0, 100);
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::setSpeechProcessor(bool on, int level)
{
    m_processorEnabled = on;
    m_processorLevel = std::clamp(level, 0, 100);
    m_dsp.setProcessor(m_processorEnabled,
                       static_cast<double>(m_processorLevel) * 0.2);
    captureBandState();
    emit operatingStateChanged();
}

void SunSdrTxSimulationBackend::submitTxAudio(
    const QByteArray& int16Stereo, int sampleRateHz, bool clientLeveled)
{
    Q_UNUSED(clientLeveled);
    SunSdrTxMode mode{};
    const bool cwMode = parseMode(m_mode, mode)
        && (mode == SunSdrTxMode::Cwl || mode == SunSdrTxMode::Cwu);
    if (!m_runtime.modulationAdmitted() || sampleRateHz != SunSdrTxDsp::kInputRateHz
        || (int16Stereo.size() % 4) != 0 || m_tuning || cwMode) {
        return;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(int16Stereo.constData());
    std::vector<float> monitor;
    if (m_monitorEnabled) {
        monitor.reserve(static_cast<std::size_t>(int16Stereo.size() / 2));
    }
    for (qsizetype offset = 0; offset < int16Stereo.size(); offset += 4) {
        const std::uint16_t leftBits = static_cast<std::uint16_t>(bytes[offset])
            | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8);
        const std::uint16_t rightBits = static_cast<std::uint16_t>(bytes[offset + 2])
            | (static_cast<std::uint16_t>(bytes[offset + 3]) << 8);
        const float left = static_cast<std::int16_t>(leftBits) / 32768.0F;
        const float right = static_cast<std::int16_t>(rightBits) / 32768.0F;
        if (m_monitorEnabled) {
            const float gain = static_cast<float>(m_monitorLevel) / 100.0F;
            monitor.push_back(left * gain);
            monitor.push_back(right * gain);
        }
        m_micBlock[m_micFill++] = 0.5F * (left + right);
        if (m_micFill == m_micBlock.size()) {
            processMicBlock();
        }
    }
    if (!monitor.empty()) {
        emit audioFrameReady(QByteArray(
            reinterpret_cast<const char*>(monitor.data()),
            static_cast<qsizetype>(monitor.size() * sizeof(float))));
    }
}

void SunSdrTxSimulationBackend::invokeExtension(
    const QString& ns, const QString& verb, quint64 requestId, const QVariant& arg)
{
    if (ns != QLatin1String("sunsdr.txSimulation")) {
        if (requestId != 0) {
            emit extensionError(requestId, QStringLiteral("Unknown extension namespace"));
        }
        return;
    }
    if (verb == QLatin1String("status")) {
        const QVariantMap status{
            {QStringLiteral("state"), static_cast<int>(m_controller.state())},
            {QStringLiteral("commands"), static_cast<qulonglong>(recordedCommandCount())},
            {QStringLiteral("datagrams"), static_cast<qulonglong>(generatedDatagramCount())},
            {QStringLiteral("networkCapable"), false},
        };
        if (requestId != 0) {
            emit extensionResult(requestId, status);
        }
        return;
    }
    if (verb == QLatin1String("abort")) {
        m_controller.onShutdown();
        m_tuning = false;
        publishTxState(false, false);
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("timeout")
        || verb == QLatin1String("audioLoss")
        || verb == QLatin1String("underrun")
        || verb == QLatin1String("shutdown")) {
        if (verb == QLatin1String("timeout")) {
            m_controller.onTimeout();
        } else if (verb == QLatin1String("audioLoss")) {
            m_controller.onAudioLoss();
        } else if (verb == QLatin1String("underrun")) {
            m_controller.onUnderrun();
        } else {
            m_controller.onShutdown();
        }
        m_tuning = false;
        publishTxState(false, false);
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("hardwarePttPacket")) {
        const QByteArray bytes = arg.toByteArray();
        const auto* first = reinterpret_cast<const std::uint8_t*>(bytes.constData());
        const std::optional<bool> asserted = decodeHardwarePtt(
            std::span<const std::uint8_t>(first, static_cast<std::size_t>(bytes.size())));
        if (!asserted.has_value()) {
            if (requestId != 0) {
                emit extensionError(requestId,
                                    QStringLiteral("Invalid hardware PTT packet"));
            }
            return;
        }
        setKeying(*asserted, BackendKeyingSource::HardwarePtt);
        if (requestId != 0) {
            emit extensionResult(requestId, *asserted);
        }
        return;
    }
    if (verb == QLatin1String("setBandRouting")) {
        if (m_controller.state() != TxSessionState::Rx) {
            if (requestId != 0) {
                emit extensionError(requestId,
                                    QStringLiteral("TX routing cannot change while active"));
            }
            return;
        }
        const QVariantMap routing = arg.toMap();
        const QString antenna = routing.value(QStringLiteral("antenna"))
                                    .toString().trimmed().toUpper();
        if (antenna == QLatin1String("A2")) {
            m_txAntenna = HfTxAntenna::A2;
        } else if (antenna == QLatin1String("A3")) {
            m_txAntenna = HfTxAntenna::A3;
        } else if (antenna == QLatin1String("DIRECT_DAC")) {
            m_txAntenna = HfTxAntenna::DirectDac;
        } else {
            if (requestId != 0) {
                emit extensionError(requestId, QStringLiteral("Invalid HF TX antenna"));
            }
            return;
        }
        m_externalPaEnabled =
            routing.value(QStringLiteral("externalPaEnabled"), false).toBool();
        captureBandState();
        emit operatingStateChanged();
        if (requestId != 0) {
            emit extensionResult(requestId, routing);
        }
        return;
    }
    if (requestId != 0) {
        emit extensionError(requestId, QStringLiteral("Unknown TX simulation verb"));
    }
}

TxSessionState SunSdrTxSimulationBackend::txState() const noexcept
{
    return m_controller.state();
}

std::size_t SunSdrTxSimulationBackend::recordedCommandCount() const noexcept
{
    return m_transport.commands.size();
}

std::size_t SunSdrTxSimulationBackend::generatedDatagramCount() const noexcept
{
    return static_cast<std::size_t>(m_generatedDatagrams);
}

std::vector<Command> SunSdrTxSimulationBackend::recordedCommands() const
{
    std::vector<Command> result;
    result.reserve(m_transport.commands.size());
    for (const TxCommandDatagram& datagram : m_transport.commands) {
        result.push_back(datagram.command);
    }
    return result;
}

std::vector<TxCommandDatagram>
SunSdrTxSimulationBackend::recordedDatagrams() const
{
    return m_transport.commands;
}

void SunSdrTxSimulationBackend::publishInitialState()
{
    MeterDef mic;
    mic.index = 1;
    mic.source = QStringLiteral("TX");
    mic.name = QStringLiteral("MIC");
    mic.unit = QStringLiteral("dBFS");
    mic.low = -140.0;
    mic.high = 0.0;
    mic.description = QStringLiteral("Offline TX microphone peak");
    emit meterDefined(mic);
    MeterDef iq = mic;
    iq.index = 2;
    iq.name = QStringLiteral("IQPEAK");
    iq.description = QStringLiteral("Offline modulated IQ peak");
    emit meterDefined(iq);

    RadioDelta radio;
    radio.model = modelName();
    radio.nickname = QStringLiteral("TX SIMULATION — OFFLINE");
    radio.slicesAvailable = 0;
    emit radioChanged(radio);

    SliceDelta slice;
    slice.panId = QString::fromLatin1(kPanId);
    slice.letter = QStringLiteral("A");
    slice.frequency = m_frequencyHz / 1.0e6;
    slice.mode = m_mode;
    slice.filterLow = m_filterLow;
    slice.filterHigh = m_filterHigh;
    slice.agcMode = QStringLiteral("med");
    slice.agcThreshold = 65;
    slice.modeList = QStringList{QStringLiteral("USB"), QStringLiteral("LSB"),
                                 QStringLiteral("AM"), QStringLiteral("DSB"),
                                 QStringLiteral("CWU"), QStringLiteral("CWL"),
                                 QStringLiteral("DIGU"), QStringLiteral("DIGL"),
                                 QStringLiteral("NFM")};
    slice.active = true;
    slice.txSlice = true;
    slice.inUse = true;
    emit sliceChanged(kSliceId, slice);
    emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                   m_frequencyHz / 1.0e6, 0.3125);

    TransmitDelta tx;
    tx.rfPower = m_txPowerPercent;
    tx.tunePower = m_tunePowerPercent;
    tx.maxPowerLevel = 0;
    tx.micSelection = QStringLiteral("PC");
    tx.txFilterLow = m_txFilterLowCut;
    tx.txFilterHigh = m_txFilterHighCut;
    tx.mox = false;
    tx.tune = false;
    emit transmitChanged(tx);
}

void SunSdrTxSimulationBackend::publishTxState(bool keyed, bool tuning)
{
    TransmitDelta delta;
    delta.mox = keyed && !tuning;
    delta.tune = keyed && tuning;
    delta.transmitFreq = m_frequencyHz / 1.0e6;
    emit transmitChanged(delta);
    emit keyingStateChanged(keyed);
}

void SunSdrTxSimulationBackend::drainDuePackets()
{
    const std::uint64_t underrunsBefore = m_pacer.underruns();
    SunSdrTxPacketPacer::Datagram datagram{};
    while (m_pacer.takeDue(SunSdrTxPacketPacer::Clock::now(), datagram)) {
        if (m_sinkHistory.size() == kSinkHistoryLimit) {
            m_sinkHistory.pop_front();
        }
        m_sinkHistory.push_back(datagram);
        ++m_generatedDatagrams;
    }
    if (m_pacer.underruns() != underrunsBefore) {
        m_controller.onUnderrun();
        m_tuning = false;
        publishTxState(false, false);
        return;
    }
    if (m_tuning) {
        queueTunePackets();
    }
}

void SunSdrTxSimulationBackend::queueTunePackets()
{
    SunSdrTxPacketPacer::Packet carrier{};
    carrier.fill({0.05F, 0.0F});
    while (m_pacer.queuedPackets() < 4 && m_pacer.enqueue(carrier)) {
    }
}

void SunSdrTxSimulationBackend::queueCwPackets()
{
    constexpr double kAmplitude = 0.05;
    constexpr double kRampSamples = kTxWireRateHz * 0.005;
    while (m_pacer.queuedPackets() < 4) {
        SunSdrTxPacketPacer::Packet carrier{};
        for (std::complex<float>& sample : carrier) {
            if (m_cwKeyDown) {
                m_cwEnvelope = std::min(1.0, m_cwEnvelope + 1.0 / kRampSamples);
            } else {
                m_cwEnvelope = std::max(0.0, m_cwEnvelope - 1.0 / kRampSamples);
            }
            const double shaped = 0.5 - 0.5 * std::cos(
                std::numbers::pi * m_cwEnvelope);
            sample = {static_cast<float>(kAmplitude * shaped), 0.0F};
        }
        if (!m_pacer.enqueue(carrier)) {
            break;
        }
    }
}

void SunSdrTxSimulationBackend::processMicBlock()
{
    m_micFill = 0;
    if (!m_dsp.processMicrophone(m_micBlock)) {
        m_controller.onAudioLoss();
        m_tuning = false;
        publishTxState(false, false);
        return;
    }
    emit meterUpdate(QStringLiteral("TX:MIC"), m_dsp.microphonePeakDbfs());
    emit meterUpdate(QStringLiteral("TX:IQPEAK"), m_dsp.iqPeakDbfs());
}

TxSessionPlan SunSdrTxSimulationBackend::sessionPlan() const
{
    TxSessionPlan plan;
    plan.displayedCarrierHz = m_frequencyHz;
    plan.txAntenna = m_txAntenna;
    const int drive = m_tuning ? m_tunePowerPercent : m_txPowerPercent;
    plan.rawDrive = driveByte(drive);
    plan.externalPaEnabled = m_externalPaEnabled;
    plan.rxFrequencyRestore = {encodeTxFrequency(m_frequencyHz)};
    plan.rxAntennaRestore = encodeHfTxAntenna(HfTxAntenna::A2);
    return plan;
}

TxIntentSource SunSdrTxSimulationBackend::intentSource(BackendKeyingSource source)
{
    switch (source) {
    case BackendKeyingSource::Tune: return TxIntentSource::Tune;
    case BackendKeyingSource::Cat: return TxIntentSource::Cat;
    case BackendKeyingSource::Tci: return TxIntentSource::Tci;
    case BackendKeyingSource::HardwarePtt: return TxIntentSource::HardwarePtt;
    case BackendKeyingSource::DigitalAudio: return TxIntentSource::DigitalAudio;
    case BackendKeyingSource::UiMox: return TxIntentSource::UiMox;
    }
    return TxIntentSource::UiMox;
}

bool SunSdrTxSimulationBackend::parseMode(
    const QString& text, SunSdrTxMode& mode)
{
    const QString normalized = text.trimmed().toUpper();
    if (normalized == QLatin1String("LSB")) mode = SunSdrTxMode::Lsb;
    else if (normalized == QLatin1String("USB")) mode = SunSdrTxMode::Usb;
    else if (normalized == QLatin1String("DSB")) mode = SunSdrTxMode::Dsb;
    else if (normalized == QLatin1String("AM")) mode = SunSdrTxMode::Am;
    else if (normalized == QLatin1String("CWL")) mode = SunSdrTxMode::Cwl;
    else if (normalized == QLatin1String("CWU")) mode = SunSdrTxMode::Cwu;
    else if (normalized == QLatin1String("DIGL")) mode = SunSdrTxMode::Digl;
    else if (normalized == QLatin1String("DIGU")) mode = SunSdrTxMode::Digu;
    else if (normalized == QLatin1String("NFM")) mode = SunSdrTxMode::Nfm;
    else return false;
    return true;
}

QString SunSdrTxSimulationBackend::bandKeyForHz(double hz)
{
    const double mhz = hz / 1.0e6;
    for (const BandDef& band : kBands) {
        if (mhz >= band.lowMhz && mhz <= band.highMhz) {
            return QString::fromLatin1(band.name);
        }
    }
    return QStringLiteral("GEN");
}

double SunSdrTxSimulationBackend::micGainLinear(int level) noexcept
{
    const int clamped = std::clamp(level, 0, 100);
    if (clamped == 0) {
        return 0.0;
    }
    // Match Aether's established host-modulated TX law: 50 is unity and each
    // slider step is 0.4 dB, providing +/-20 dB around the default.
    return std::pow(10.0, (static_cast<double>(clamped) - 50.0) * 0.4 / 20.0);
}

std::uint8_t SunSdrTxSimulationBackend::driveByte(int percent) noexcept
{
    const int clamped = std::clamp(percent, 0, 100);
    return static_cast<std::uint8_t>(std::lround(
        static_cast<double>(clamped) * 255.0 / 100.0));
}

SunSdrTxFilter SunSdrTxSimulationBackend::effectiveTxFilter(
    SunSdrTxMode mode, int lowCutHz, int highCutHz) noexcept
{
    const double low = static_cast<double>(std::max(0, lowCutHz));
    const double high = static_cast<double>(std::max(lowCutHz + 1, highCutHz));
    switch (mode) {
    case SunSdrTxMode::Lsb:
    case SunSdrTxMode::Digl:
    case SunSdrTxMode::Cwl:
        return {-high, -low};
    case SunSdrTxMode::Dsb:
    case SunSdrTxMode::Am:
        return {-high, high};
    case SunSdrTxMode::Nfm:
        return {std::max(300.0, low), std::min(3000.0, high)};
    case SunSdrTxMode::Usb:
    case SunSdrTxMode::Digu:
    case SunSdrTxMode::Cwu:
        return {low, high};
    }
    return {low, high};
}

void SunSdrTxSimulationBackend::captureBandState()
{
    TxBandState state;
    state.mode = m_mode;
    state.drivePercent = m_txPowerPercent;
    state.tunePercent = m_tunePowerPercent;
    state.filterLowHz = m_txFilterLowCut;
    state.filterHighHz = m_txFilterHighCut;
    state.micGain = m_micGain;
    state.monitorLevel = m_monitorLevel;
    state.monitorEnabled = m_monitorEnabled;
    state.processorEnabled = m_processorEnabled;
    state.processorLevel = m_processorLevel;
    state.antenna = m_txAntenna;
    state.externalPaEnabled = m_externalPaEnabled;
    m_bandSettings.insert(m_currentBandKey, state);
}

void SunSdrTxSimulationBackend::restoreBandState(const QString& bandKey)
{
    const TxBandState state = m_bandSettings.value(bandKey, TxBandState{});
    m_mode = state.mode;
    m_txPowerPercent = state.drivePercent;
    m_tunePowerPercent = state.tunePercent;
    m_txFilterLowCut = state.filterLowHz;
    m_txFilterHighCut = state.filterHighHz;
    m_micGain = state.micGain;
    m_monitorLevel = state.monitorLevel;
    m_monitorEnabled = state.monitorEnabled;
    m_processorEnabled = state.processorEnabled;
    m_processorLevel = state.processorLevel;
    m_txAntenna = state.antenna;
    m_externalPaEnabled = state.externalPaEnabled;
    SunSdrTxMode mode{};
    if (!parseMode(m_mode, mode)) {
        return;
    }
    const SunSdrTxFilter receiveFilter = SunSdrTxDsp::defaultFilter(mode);
    m_filterLow = static_cast<int>(receiveFilter.lowHz);
    m_filterHigh = static_cast<int>(receiveFilter.highHz);
    if (m_connected) {
        m_dsp.setMode(mode, effectiveTxFilter(
            mode, m_txFilterLowCut, m_txFilterHighCut));
        m_dsp.setMicrophoneGain(micGainLinear(m_micGain));
        m_dsp.setProcessor(m_processorEnabled,
                           static_cast<double>(m_processorLevel) * 0.2);
    }
}

} // namespace AetherSDR::sunsdr
