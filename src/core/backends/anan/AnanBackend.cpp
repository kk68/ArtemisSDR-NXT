// =================================================================
// src/core/backends/anan/AnanBackend.cpp  (AetherSunSDR)
// =================================================================
// See AnanBackend.h.
// =================================================================

#include "AnanBackend.h"
#include "core/backends/HostSpectrumCalibration.h"
#include "AnanDiscovery.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/RadioSettingsScope.h"
#include "core/backends/hl2/Hl2FreqCal.h"
#include "core/backends/MeterDef.h"
#include "core/backends/RadioDelta.h"
#include "core/backends/SliceDelta.h"

#include <QDateTime>
#include <QJsonObject>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace AetherSDR::anan {

namespace {

// ANT1..3 feed the Alex T/R path; EXT1/EXT2/XVTR are the receive-only inputs
// selected through the RX-only mux with the bypass-out relay engaged
// (Thetis netInterface.c:479-481 SetAntBits via NereusSDR AlexController).
struct AntennaRouting { int rxAntenna; int rxOnly; bool rxOut; };

AntennaRouting routingFor(const QString& antenna, int currentRxAntenna)
{
    if (antenna == QLatin1String("ANT1")) return {1, 0, false};
    if (antenna == QLatin1String("ANT2")) return {2, 0, false};
    if (antenna == QLatin1String("ANT3")) return {3, 0, false};
    if (antenna == QLatin1String("EXT2")) return {currentRxAntenna, 1, true};
    if (antenna == QLatin1String("EXT1")) return {currentRxAntenna, 2, true};
    if (antenna == QLatin1String("XVTR")) return {currentRxAntenna, 3, true};
    return {1, 0, false};
}

const QStringList& rxAntennaNames()
{
    static const QStringList names{
        QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("ANT3"),
        QStringLiteral("EXT1"), QStringLiteral("EXT2"), QStringLiteral("XVTR")};
    return names;
}

QStringList attenuatorLabels()
{
    QStringList labels;
    for (int dB = 0; dB <= 31; ++dB) {
        labels << QStringLiteral("-%1 dB").arg(dB);
    }
    return labels;
}

} // namespace

AnanBackend::AnanBackend(QObject* parent)
    : IRadioBackend(parent), m_dsp(this), m_txSession(*this, *this),
      m_txAudioResampler(std::make_unique<Resampler>(24'000, 48'000, 4096))
{
    // This backend sends its own full-span waterfall rows (handleSpectrum),
    // so the model must not synthesise a second, on-screen-span row from
    // every spectrum frame. Without this the two interleaved: after a zoom
    // out every second history row had nothing outside the old span and the
    // sides showed at half brightness (KK68 bench 2026-09-15, wf-debug log:
    // 2750-bin rows between the 13926-bin ones). The SunSDR sets the same.
    setProperty("separateWaterfallRows", true);
    m_txDsp.setPacketHandler([this](const DucPacket& packet) {
        if (!enqueueTxAudioPacket(packet)) {
            // The pacer fell behind the microphone: drop the block rather
            // than block the audio thread. Counted through the pacer's own
            // silence insertion on the other side.
        }
    });
    // MON: the TX DSP demodulates its own output while keyed and hands 24 kHz
    // mono blocks here for the RX audio bus. handleAudio() stops emitting its
    // silenced receiver frames while this is on (m_txMonitorOn), so the
    // monitor is the bus's only producer during MOX — the ArtemisSDR-Next
    // owner-switch. Runs on whichever thread drives the TX DSP: the GUI
    // thread for voice, the pacer thread for a two-tone TUNE (which the
    // operator therefore also hears, as in ArtemisSDR-Next).
    m_txDsp.monitor().setHandler([this](std::span<const float> mono) {
        if (!m_txMuteRx.load(std::memory_order_acquire)) return;
        emit audioFrameReady(AetherSDR::dsp::txMonitorStereoFrame(mono));
    });
    // The socket and the whole receive DSP hot path stay off the GUI event
    // loop, exactly as SunSDR does: the client invokes the IQ handler
    // synchronously on this thread.
    m_rxThread = std::make_unique<QThread>();
    m_rxThread->setObjectName(QStringLiteral("anan-rx"));
    m_client = std::make_unique<AnanClient>();
    m_client->moveToThread(m_rxThread.get());
    m_rxThread->start();
    m_rxThread->setPriority(QThread::TimeCriticalPriority);

    initializeExtraReceivers();
    m_client->setIqHandler([this](int ddc, const float* iq, int pairs) {
        if ((ddc != kDdc && ddc != kDdc + 1) || !m_rxEnabled.load(std::memory_order_acquire)) {
            return;
        }
        std::vector<std::complex<float>> block;
        block.reserve(static_cast<std::size_t>(pairs));
        for (int i = 0; i < pairs; ++i) {
            block.emplace_back(iq[2 * i], iq[2 * i + 1]);
        }
        processRxWindow(ddc - kDdc, block);
    });
    m_client->setPureSignalPairHandler([this](const float* reference, const float* feedback, int pairs) {
        feedPureSignal(reference, feedback, pairs);
    });
    // Diversity: the synced pair replaces the single DDC2 stream while it is
    // on; the combined block goes down the same receive DSP.
    m_client->setDiversityPairHandler([this](const float* adc0, const float* adc1, int pairs) {
        if (pairs <= 0 || !m_rxEnabled.load(std::memory_order_acquire)) {
            return;
        }
        const bool refAdc1 = m_divRef.load(std::memory_order_relaxed) == 1;
        m_divBlock.resize(static_cast<std::size_t>(pairs));
        combineDiversity(refAdc1 ? adc1 : adc0, refAdc1 ? adc0 : adc1, pairs,
                         m_divCos.load(std::memory_order_relaxed),
                         m_divSin.load(std::memory_order_relaxed), m_divBlock.data());
        processRxWindow(0, m_divBlock);
    });
    connect(m_client.get(), &AnanClient::firstIqReceived, this, &AnanBackend::onFirstIq,
            Qt::QueuedConnection);
    connect(m_client.get(), &AnanClient::connectTimedOut, this, &AnanBackend::onConnectTimeout,
            Qt::QueuedConnection);
    connect(m_client.get(), &AnanClient::statusReceived, this, &AnanBackend::onStatus,
            Qt::QueuedConnection);
    // Network diagnostics. The client publishes from anan-rx; the copy lands
    // here, so linkStats() is a plain read on the reader's thread.
    qRegisterMetaType<AetherSDR::IRadioBackend::LinkStats>();
    connect(m_client.get(), &AnanClient::linkCountersUpdated, this,
            [this](const IRadioBackend::LinkStats& c) {
        if (!m_connected)
            return;   // a late window from a closed session
        m_link.rxBytes = c.rxBytes;
        m_link.txBytes = c.txBytes;
        m_link.rxPackets = c.rxPackets;
        m_link.rxPacketsLost = c.rxPacketsLost;
        // rttMs is owned by publishLinkStats(): ICMP echo times it.
        m_link.gapMs = c.gapMs;
        m_link.gapMaxMs = c.gapMaxMs;
        m_link.jitterMs = c.jitterMs;
        m_link.localEndpoint = c.localEndpoint;
        m_link.streams = c.streams;
    }, Qt::QueuedConnection);
    m_linkStatsTimer = new QTimer(this);
    m_linkStatsTimer->setInterval(1000);
    connect(m_linkStatsTimer, &QTimer::timeout, this, &AnanBackend::publishLinkStats);

    connect(&m_dsp, &hl2::Hl2RxDsp::audioReady, this,
            [this](const std::vector<float>& pcm) { handleAudio(pcm); },
            Qt::DirectConnection);
    connect(&m_dsp, &hl2::Hl2RxDsp::spectrumReady, this,
            [this](const std::vector<float>& bins) { handleSpectrum(bins); },
            Qt::DirectConnection);
    connect(&m_dsp, &hl2::Hl2RxDsp::meterUpdate, this,
            [this](float dbfs) { handleMeter(dbfs); });

    // Overload tracking and auto-attenuation, Thetis's 200 ms cadence.
    {
        StepAttenuatorController::Config cfg;
        cfg.minLevel = 0;
        cfg.maxLevel = 31;
        m_autoAtt.setConfig(cfg);
        m_autoAtt.setBand(txBandKeyForHz(m_frequencyHz));
        m_autoAttTimer = new QTimer(this);
        m_autoAttTimer->setInterval(200);
        connect(m_autoAttTimer, &QTimer::timeout, this, &AnanBackend::onAutoAttTick);
        m_autoAttTimer->start();
    }
    // Transmit spectrum from the outgoing DUC packets, SunSDR's 40 ms cadence.
    m_txSpectrumTimer = new QTimer(this);
    m_txSpectrumTimer->setInterval(40);
    connect(m_txSpectrumTimer, &QTimer::timeout, this, &AnanBackend::onTxSpectrumTick);
    // PureSignal status and feedback-level control, pihpsdr's 250 ms cadence.
    m_psTimer = new QTimer(this);
    m_psTimer->setInterval(250);
    connect(m_psTimer, &QTimer::timeout, this, &AnanBackend::onPureSignalTick);

    // A zoom sweep fires bandwidth requests far faster than a DDC rate
    // change can settle; coalesce them the way the HL2 backend does.
    m_rateThrottle = new QTimer(this);
    m_rateThrottle->setSingleShot(true);
    m_rateThrottle->setInterval(kRateChangeThrottleMs);
    connect(m_rateThrottle, &QTimer::timeout, this, [this] {
        if (m_pendingBandwidthHz <= 0.0) return;
        const double pending = m_pendingBandwidthHz;
        m_pendingBandwidthHz = 0.0;
        applyPanBandwidth(pending);
        m_rateThrottle->start();
    });
    publishRealtimeGeometry();
}

// ── Rates and geometry ──────────────────────────────────────────────────────

bool AnanBackend::isSupportedRate(int rateHz) noexcept
{
    return rateHz == 48'000 || rateHz == 96'000 || rateHz == 192'000 || rateHz == 384'000;
}

double AnanBackend::usableSpanHz(int rateHz) noexcept
{
    return rateHz * kUsableFraction;
}

// The smallest rate whose flat region covers the request; 384 kHz beyond that.
int AnanBackend::rateForBandwidth(double hz) noexcept
{
    for (const int rate : {48'000, 96'000, 192'000, 384'000}) {
        if (usableSpanHz(rate) >= hz) return rate;
    }
    return 384'000;
}

void AnanBackend::publishRealtimeGeometry() noexcept
{
    m_rtRateHz.store(m_ddcRateHz, std::memory_order_release);
    m_rtPanCenterHz.store(m_panCenterHz, std::memory_order_release);
    m_rtViewCenterHz.store(m_viewCenterHz, std::memory_order_release);
    m_rtDisplayBandwidthHz.store(m_displayBandwidthHz > 0.0 ? m_displayBandwidthHz
                                                             : usableSpanHz(m_ddcRateHz),
                                 std::memory_order_release);
}

hl2::Hl2RxDsp::Config AnanBackend::dspConfig() const
{
    hl2::Hl2RxDsp::Config config;
    config.inputSampleRateHz = m_ddcRateHz;
    // Bin width stays near 23 Hz at every rate (96k/4096, 192k/8192,
    // 384k/16384), so a zoomed-in trace keeps its resolution now that the
    // DDC rate no longer drops on a zoom in. Frames are produced every
    // quarter FFT so the operator's pan frame rate is reachable at 384 kHz
    // (a full 16384-sample frame alone would cap it at 23 fps).
    config.fftSize = m_ddcRateHz >= 384'000 ? 16384 : m_ddcRateHz >= 192'000 ? 8192 : 4096;
    config.spectrumHopSize = config.fftSize / 4;
    config.mode = dspMode(m_mode);
    config.filterLowHz = m_filterLow;
    config.filterHighHz = m_filterHigh;
    config.agcMode = wdspAgcMode(m_agcMode);
    config.maximumAgcGainDb = 120.0;
    config.blockForOutput = true;
    return config;
}

void AnanBackend::publishPanGeometry()
{
    const double span = m_displayBandwidthHz > 0.0 ? m_displayBandwidthHz : usableSpanHz(m_ddcRateHz);
    const double center = m_viewCenterHz > 0.0 ? m_viewCenterHz : m_panCenterHz;
    emit panCenterBandwidthChanged(QString::fromLatin1(kPanId), center / 1.0e6, span / 1.0e6);
}

// Live DDC rate change: rebuild the WDSP chain for the new input rate, then
// tell the radio (Thetis re-sends the Rx-specific packet with the new kHz
// value while running; NereusSDR setSampleRate does the same).
bool AnanBackend::applySampleRate(int rateHz)
{
    if (!isSupportedRate(rateHz) || rateHz == m_ddcRateHz) {
        return rateHz == m_ddcRateHz;
    }
    const int previous = m_ddcRateHz;
    m_ddcRateHz = rateHz;
    if (m_connected) {
        std::string error;
        if (!m_dsp.configure(dspConfig(), &error)) {
            m_ddcRateHz = previous;
            emit configurationWarning(QStringLiteral("ANAN DSP could not switch to %1 kHz: %2")
                                          .arg(rateHz / 1000).arg(QString::fromStdString(error)));
            return false;
        }
        m_dsp.setAgcThreshold(m_agcThresholdDbm);
        m_dsp.setShift(m_frequencyHz - m_panCenterHz);
        // The operator's pan frame rate survives the rate switch; this used
        // to reset it to 25 on every zoom that crossed a DDC rate.
        m_dsp.setSpectrumRateFps(m_panFrameRateFps);
        std::array<SliceConfig, 5> slices{};
        slices[0].live = true;
        slices[0].frequencyHz = static_cast<std::int64_t>(m_panCenterHz);
        slices[0].sampleRateHz = m_ddcRateHz;
        CommandState scratch;
        const DdcAssignment assignment = assignDdcs(scratch, slices);
        onClient([assignment](AnanClient& c) { c.setDdcAssignment(assignment); });
    }
    emit capabilitiesChanged();
    qCInfo(lcAnan) << "ANAN backend: DDC rate" << previous << "->" << m_ddcRateHz << "Hz";
    return true;
}

void AnanBackend::applyPanBandwidth(double hz)
{
    // The DDC rate only ever rises. A zoom in used to drop it (384 -> 192 ->
    // 96 kHz on the bench log, 2026-09-14), and every switch rebuilds the
    // WDSP chain: a few seconds of audio dropout and a waterfall restart per
    // wheel click. A higher rate than the span needs costs nothing but
    // network bandwidth; the display crops. Thetis keeps one rate per
    // receiver for the same reason.
    const int rate = std::max(m_sessionDdcRateHz, std::min(m_sessionDdcRateHz, rateForBandwidth(hz)));
    applySampleRate(rate);
    const double usable = usableSpanHz(m_ddcRateHz);
    m_displayBandwidthHz = qBound(kMinDisplayBandwidthHz, hz, usable);
    if (m_viewCenterHz > 0.0) {
        const double maxOffset = std::max(0.0, (usable - m_displayBandwidthHz) * 0.5);
        m_viewCenterHz = qBound(m_panCenterHz - maxOffset, m_viewCenterHz, m_panCenterHz + maxOffset);
    }
    publishRealtimeGeometry();
    publishPanGeometry();
    emit operatingStateChanged();
}

AnanBackend::~AnanBackend()
{
    // Unkey before the client goes: the controller's rollback sends PTT off
    // and PA off through the still-running client thread.
    m_txSession.onShutdown();
    m_rxEnabled.store(false, std::memory_order_release);
    if (m_rxThread && m_rxThread->isRunning()) {
        QMetaObject::invokeMethod(m_client.get(), [client = m_client.get()]() {
            client->close();
        }, Qt::BlockingQueuedConnection);
        m_rxThread->quit();
        m_rxThread->wait();
    }
    m_client.reset();
}

// ── Capabilities and persistence ────────────────────────────────────────────

RadioCapabilities AnanBackend::capabilities() const
{
    RadioCapabilities c;
    c.family = QStringLiteral("anan");
    c.manufacturer = QStringLiteral("Apache Labs");
    c.model = m_model;
    c.maxSlices = 8;
    c.maxPanadapters = 2;
    // 768 and 1536 kHz exist in the gateware but the host chain is not
    // budgeted for them yet.
    c.sampleRatesHz = {48'000, 96'000, 192'000, 384'000};
    c.tuningMinHz = 0.0;
    c.tuningMaxHz = 61'440'000.0;   // Nyquist of the 122.88 MHz ADC clock
    // A4: host-modulated transmit through the serialized session
    // controller (AnanBackend_Tx.cpp). Live keying is operator-gated by
    // docs/anan/TX4_READINESS.md.
    c.canTransmit = true;
    c.hasTxFilterControls = true;
    c.hasHostPureSignal = true;
    c.hasHostDiversity = true;     // two receive ADCs on the 7000DLE / 8000DLE / G2
    c.hasHardwarePttInput = true;  // mic jack / rear PTT reported in the status packet
    // The radio tunes off a 122.88 MHz crystal it cannot characterise; the
    // host applies the error as Thetis' correction factor (Radio Setup ->
    // Frequency Calibration, shared with the HL2, stored per radio).
    c.hostFrequencyCalibration = true;
    c.frequencyCalibrationNamespace = QStringLiteral("anan");
    c.nominalClockHz = kNominalClockHz;
    c.hostModulates = true;
    c.takesTxAudioOverSeam = true;
    c.hasRadioSideDsp = false;
    c.hasHostNoiseBlanker = true;
    c.hasHostAutoNotch = true;
    c.hasHostNoiseReduction = true;
    c.hasHostAutoAttenuation = true;
    c.hasHostTxDriveCalibration = true;
    c.txDriveCalibrationNamespace = QStringLiteral("anan");
    c.txPowerAdcMeasuresVoltage = true;  // Thetis Alex bridge: watts = volts squared / coefficient
    c.hasHostAutoAgcThreshold = true;
    c.extensions.insert(QStringLiteral("spectrum.units"), QStringLiteral("dBm/Hz"));
    // Preserve the existing AUTO AGC threshold domain when changing the trace
    // from bin-width normalization to the Hann equivalent noise bandwidth.
    const int fftSize = m_ddcRateHz >= 384000 ? 16384 : m_ddcRateHz >= 192000 ? 8192 : 4096;
    c.extensions.insert(QStringLiteral("spectrum.rbwHz"),
        HostSpectrumCalibration::hannNoiseBandwidthHz(m_ddcRateHz, fftSize));
    const double shift = -10.0 * std::log10(1.5 * fftSize / (fftSize - 1.0));
    c.extensions.insert(QStringLiteral("spectrum.displayShiftDb"), shift);
    // Manual notches run in WDSP on every host receive chain, as on the
    // SunSDR: the same Hl2RxDsp, the same bounds.
    c.maxNotchFilters = 1024;
    c.notchHasDepth = false;
    c.notchMinWidthHz = hl2::Hl2RxDsp::kMinNotchWidthHz;
    c.notchMaxWidthHz = 6000.0;
    c.hasRadioSideWaterfallAutoBlack = false;
    c.hasProfiles = false;
    c.hasMultiClientSessions = false;
    c.radioOwnsDbmScale = false;
    c.receiveOnlyModes = {};
    c.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::Tuning
                            | RadioCapabilities::ClientSettingsDomain::Passband
                            | RadioCapabilities::ClientSettingsDomain::SpanRate
                            | RadioCapabilities::ClientSettingsDomain::RfGain
                            | RadioCapabilities::ClientSettingsDomain::Agc
                            // RF/tune power, mic gain, TX filter, monitor and
                            // processor per band (txSetpoints). Undeclared
                            // until 2026-09-14, which is why the sliders reset.
                            | RadioCapabilities::ClientSettingsDomain::TxSetpoints
                            // Keyer speed, pitch, break-in, delay, sidetone,
                            // iambic and paddle settings live in the client
                            // (TransmitModel); without this domain the Phone/CW
                            // panel came back at construction defaults on
                            // every restart. Restore never keys anything.
                            | RadioCapabilities::ClientSettingsDomain::Cw
                            | RadioCapabilities::ClientSettingsDomain::RxDsp;
    return c;
}

void AnanBackend::observeHardwarePtt(bool raw)
{
    if (raw != m_hwPttLastRaw) {
        m_hwPttLastRaw = raw;
        m_hwPttStable = 1;
        return;
    }
    if (m_hwPttStable >= kHwPttDebouncePackets) {
        return;   // settled, already acted on
    }
    if (++m_hwPttStable < kHwPttDebouncePackets) {
        return;
    }
    // Settled. A press while the input is disabled is ignored, and enabling
    // afterwards does not key: the operator has to press again.
    const bool want = raw && m_hwPttEnabled;
    if (want == m_hwPttActive) {
        return;
    }
    m_hwPttActive = want;
    qCInfo(lcAnan) << "ANAN backend: hardware PTT input" << (raw ? "asserted" : "released")
                   << (want ? "-> key" : "-> unkey");
    emit hardwarePttChanged(want);
}

void AnanBackend::setHardwarePttEnabled(bool on, bool persist)
{
    if (m_hwPttEnabled == on) {
        return;
    }
    m_hwPttEnabled = on;
    qCInfo(lcAnan) << "ANAN backend: hardware PTT input" << (on ? "enabled" : "disabled");
    if (!on && m_hwPttActive) {
        // Turning the input off while the pedal is down must not leave the
        // transmitter keyed with nothing left to release it.
        m_hwPttActive = false;
        emit hardwarePttChanged(false);
    }
    if (persist) {
        emit operatingStateChanged();
    }
}

void AnanBackend::applyFreqCalPpb(int ppb, bool persist)
{
    const int clamped = Hl2FreqCal::clampPpb(ppb);
    m_freqCalPpb = clamped;
    m_freqCalScale = Hl2FreqCal::scaleForPpb(clamped);
    const double factor = m_freqCalScale;
    onClient([factor](AnanClient& c) { c.setFrequencyCorrection(factor); });
    if (persist && !m_serial.isEmpty()) {
        Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("anan"), m_serial), clamped);
    }
    qCInfo(lcAnan) << "ANAN backend: frequency calibration" << clamped << "ppb, factor"
                   << QString::number(factor, 'f', 9) << (persist ? "(saved)" : "(live)");
}

bool AnanBackend::lowBandwidthRequested()
{
    return AppSettings::instance()
               .value(QStringLiteral("LowBandwidthConnect"), QStringLiteral("False"))
               .toString() == QLatin1String("True");
}

void AnanBackend::applyRestoredState(const RestoredRadioState& state)
{
    // Full reset first so a same-family radio swap cannot inherit state.
    m_frequencyHz = 7'074'000.0;
    m_panCenterHz = m_frequencyHz;
    m_viewCenterHz = 0.0;
    m_sessionDdcRateHz = fixedDdcRateHz(lowBandwidthRequested());
    if (m_sessionDdcRateHz != kDefaultDdcRateHz) {
        qCInfo(lcAnan) << "ANAN backend: low bandwidth mode, DDC fixed at" << m_sessionDdcRateHz << "Hz";
    }
    m_ddcRateHz = m_sessionDdcRateHz;
    m_displayBandwidthHz = 0.0;
    m_mode = QStringLiteral("LSB");
    std::tie(m_filterLow, m_filterHigh) = defaultPassbandForMode(m_mode);
    m_agcMode = QStringLiteral("med");
    m_agcThresholdDbm = -95;
    m_attenuatorDb = 0;
    m_preampOn = false;
    m_autoAttHoldSeconds = 10;
    m_autoAtt.setMode(AutoAttMode::Off);
    m_autoAtt.setBandLevels(QJsonObject{});
    m_rxAntenna = QStringLiteral("ANT1");
    m_txAntenna = QStringLiteral("ANT1");
    m_tuningStepHz = 500;
    m_panMinDbm = -150.0;
    m_panMaxDbm = -30.0;
    m_meterCalibrationTrimDb = 0.0;
    m_audioMuted = false;
    m_audioGain = 1.0f;
    m_audioPan = 50;
    m_audioGainBands = {};
    m_audioBandKey.clear();
    m_autoNotch = false;
    m_squelchBands = {};
    m_squelchOn = false;
    m_squelchLevel = 20;
    m_nrOn = false;
    m_nrLevel = 50;
    m_nnrModel = 0;
    m_noiseStagesAfterAgc = false;
    m_nbOn = false;
    m_nbLevel = 50;
    m_txBandSettings.clear();
    m_txTuneActive = false;

    if (state.rfFrequencyHz > 0.0) {
        m_frequencyHz = state.rfFrequencyHz;
        m_panCenterHz = m_frequencyHz;
    }
    // The rate is fixed for the session (384 kHz, or 48 kHz in low bandwidth
    // mode): a persisted rate never overrides it, so a zoom never rebuilds
    // the DSP and a slow link is never asked for more than it was told.
    m_ddcRateHz = m_sessionDdcRateHz;
    const double restoredSpan = state.extension.value(QStringLiteral("displayBandwidthHz")).toDouble(0.0);
    if (restoredSpan > 0.0) {
        m_displayBandwidthHz = qBound(kMinDisplayBandwidthHz, restoredSpan, usableSpanHz(m_ddcRateHz));
    }
    if (receiveModeNames().contains(state.mode)) {
        m_mode = state.mode;
        std::tie(m_filterLow, m_filterHigh) = defaultPassbandForMode(m_mode);
    }
    if (state.filterLowHz != 0.0 || state.filterHighHz != 0.0) {
        if (state.filterLowHz < state.filterHighHz) {
            m_filterLow = static_cast<int>(state.filterLowHz);
            m_filterHigh = static_cast<int>(state.filterHighHz);
        }
    }
    if (!state.agcMode.isEmpty()) {
        m_agcMode = state.agcMode.toLower();
    }
    if (state.agcThreshold >= 0) {
        // Operator units 0..100 -> dBm, the same mapping SunSDR persists.
        m_agcThresholdDbm = qBound(-140, qRound(-140.0 + state.agcThreshold * 0.6), -20);
    }
    // The exact dBm wins over the legacy scale, which saturates at -80 dBm.
    const QJsonObject rxAgc = state.extension.value(QStringLiteral("rxAgc")).toObject();
    if (rxAgc.contains(QStringLiteral("thresholdDbm"))) {
        m_agcThresholdDbm = qBound(-140, rxAgc.value(QStringLiteral("thresholdDbm")).toInt(), -20);
    }
    if (rxAgc.contains(QStringLiteral("mode"))) {
        const QString mode = rxAgc.value(QStringLiteral("mode")).toString().toLower();
        if (!mode.isEmpty()) m_agcMode = mode;
    }
    const QJsonObject rfGain = state.extension.value(QStringLiteral("rfGain")).toObject();
    m_attenuatorDb = qBound(0, rfGain.value(QStringLiteral("attenuatorDb")).toInt(0), 31);
    m_preampOn = rfGain.value(QStringLiteral("preamp")).toBool(false);
    m_autoAttHoldSeconds = qBound(1, rfGain.value(QStringLiteral("autoAttHoldSeconds")).toInt(10), 60);
    {
        StepAttenuatorController::Config cfg = m_autoAtt.config();
        cfg.undoDelaySec = m_autoAttHoldSeconds;
        cfg.adaptiveHoldMs = m_autoAttHoldSeconds * 1000;
        m_autoAtt.setConfig(cfg);
        m_autoAtt.setMode(StepAttenuatorController::modeFromName(
            rfGain.value(QStringLiteral("autoAttMode")).toString(), AutoAttMode::Off));
        m_autoAtt.setBand(txBandKeyForHz(state.rfFrequencyHz > 0.0 ? state.rfFrequencyHz : m_frequencyHz));
        m_autoAtt.setBandLevels(rfGain.value(QStringLiteral("autoAttBands")).toObject());
        m_autoAtt.setOperatorLevel(m_attenuatorDb);
    }
    const QString rxAnt = rfGain.value(QStringLiteral("rxAntenna")).toString();
    if (rxAntennaNames().contains(rxAnt)) m_rxAntenna = rxAnt;
    const QString txAnt = rfGain.value(QStringLiteral("txAntenna")).toString();
    if (txAnt == QLatin1String("ANT1") || txAnt == QLatin1String("ANT2")
        || txAnt == QLatin1String("ANT3")) {
        m_txAntenna = txAnt;
    }
    const QJsonObject range = state.extension.value(QStringLiteral("panDbmRange")).toObject();
    if (range.contains(QStringLiteral("minDbm")) && range.contains(QStringLiteral("maxDbm"))) {
        const double lo = range.value(QStringLiteral("minDbm")).toDouble();
        const double hi = range.value(QStringLiteral("maxDbm")).toDouble();
        if (lo < hi) { m_panMinDbm = lo; m_panMaxDbm = hi; }
    }
    const int step = state.extension.value(QStringLiteral("tuningStepHz")).toInt(0);
    if (step > 0) m_tuningStepHz = step;
    m_meterTrimDefaultDb = qBound(-30.0,
        state.extension.value(QStringLiteral("meterCalibrationTrimDb")).toDouble(0.0), 30.0);
    m_meterTrimByKey.clear();
    const QJsonObject trims = state.extension.value(QStringLiteral("meterCalibrationTrims")).toObject();
    for (auto it = trims.begin(); it != trims.end(); ++it) {
        m_meterTrimByKey.insert(it.key(), qBound(-30.0, it.value().toDouble(0.0), 30.0));
    }
    refreshMeterTrim();
    // Slice audio, under the key and shape SunSDR uses for its RX1 so the two
    // families' memories read alike. Gain is stored 0..1 as the mixer holds it.
    const QJsonObject rx1Audio = state.extension.value(QStringLiteral("rx1Audio")).toObject();
    m_audioMuted = rx1Audio.value(QStringLiteral("muted")).toBool(false);
    m_audioGain = static_cast<float>(qBound(0.0,
        rx1Audio.value(QStringLiteral("audioGain")).toDouble(1.0), 1.0));
    m_audioPan = qBound(0, rx1Audio.value(QStringLiteral("audioPan")).toInt(50), 100);
    {
        const QJsonObject bands = rx1Audio.value(QStringLiteral("gainBands")).toObject();
        for (auto it = bands.begin(); it != bands.end() && m_audioGainBands.size() < 64; ++it) {
            if (it.key().isEmpty() || it.key().size() > 16 || !it.value().isDouble()) { continue; }
            m_audioGainBands.insert(it.key(), qBound(0.0, it.value().toDouble(), 1.0));
        }
        applyAudioBand();  // adopt the restored band, and its level where it has one
    }
    const QJsonObject rxDsp = state.extension.value(QStringLiteral("rxDsp")).toObject();
    m_autoNotch = rxDsp.value(QStringLiteral("autoNotch")).toBool(false);
    restoreNotches(rxDsp.value(QStringLiteral("notches")).toArray());
    {
        const QJsonObject bands = rxDsp.value(QStringLiteral("squelchBands")).toObject();
        for (auto it = bands.begin(); it != bands.end() && m_squelchBands.size() < 64; ++it) {
            if (it.key().isEmpty() || it.key().size() > 16 || !it.value().isObject()) { continue; }
            const QJsonObject band = it.value().toObject();
            if (!band.value(QStringLiteral("on")).isBool()
                || !band.value(QStringLiteral("level")).isDouble()) { continue; }
            m_squelchBands.insert(it.key(), QJsonObject{
                {QStringLiteral("on"), band.value(QStringLiteral("on")).toBool()},
                {QStringLiteral("level"), qBound(0, band.value(QStringLiteral("level")).toInt(20), 100)}});
        }
        applySquelchBand();
    }
    m_nrOn = rxDsp.value(QStringLiteral("noiseReduction")).toBool(false);
    m_nrLevel = qBound(0, rxDsp.value(QStringLiteral("noiseReductionLevel")).toInt(50), 100);
    m_nnrModel = qBound(0, rxDsp.value(QStringLiteral("nnrModel")).toInt(0),
                        WdspChannel::noiseReductionModelCount() - 1);
    m_noiseStagesAfterAgc = rxDsp.value(QStringLiteral("noiseStagesAfterAgc")).toBool(false);
    m_nbOn = rxDsp.value(QStringLiteral("noiseBlanker")).toBool(false);
    m_nbLevel = qBound(0, rxDsp.value(QStringLiteral("noiseBlankerLevel")).toInt(50), 100);
    restoreTxSetpoints(state.extension.value(QStringLiteral("txSetpoints")).toObject());
    m_hwPttEnabled = state.extension.value(QStringLiteral("hardwarePtt")).toObject()
                         .value(QStringLiteral("enabled")).toBool(false);
    {
        const QJsonObject dv = state.extension.value(QStringLiteral("diversity")).toObject();
        m_divEnabled = dv.value(QStringLiteral("enabled")).toBool(false);
        m_divGainDb = qBound(-27.0, dv.value(QStringLiteral("gainDb")).toDouble(0.0), 27.0);
        m_divPhaseDeg = qBound(-180.0, dv.value(QStringLiteral("phaseDeg")).toDouble(0.0), 180.0);
        m_divReference = dv.value(QStringLiteral("reference")).toInt(0) == 1 ? 1 : 0;
        m_divByBand.clear();
        const QJsonObject byBand = dv.value(QStringLiteral("byBand")).toObject();
        for (auto it = byBand.begin(); it != byBand.end(); ++it) {
            const QJsonObject b = it.value().toObject();
            m_divByBand.insert(it.key(), DiversityBandSetting{
                b.value(QStringLiteral("enabled")).toBool(false),
                qBound(-27.0, b.value(QStringLiteral("gainDb")).toDouble(0.0), 27.0),
                qBound(-180.0, b.value(QStringLiteral("phaseDeg")).toDouble(0.0), 180.0),
                b.value(QStringLiteral("reference")).toInt(0) == 1 ? 1 : 0});
        }
        m_divBandKey = txBandKeyForHz(m_frequencyHz);
        if (const auto it = m_divByBand.constFind(m_divBandKey); it != m_divByBand.cend()) {
            m_divEnabled = it->enabled;
            m_divGainDb = it->gainDb;
            m_divPhaseDeg = it->phaseDeg;
            m_divReference = it->reference;
        }
        applyDiversity();
    }
    {
        const QJsonObject ps = state.extension.value(QStringLiteral("pureSignal")).toObject();
        m_psEnabled = ps.value(QStringLiteral("enabled")).toBool(false);
        m_psAutoCal = ps.value(QStringLiteral("autoCal")).toBool(true);
        m_psAutoAtt = ps.value(QStringLiteral("autoAtt")).toBool(true);
        m_psAttByBand.clear();
        const QJsonObject byBand = ps.value(QStringLiteral("attByBand")).toObject();
        for (auto it = byBand.begin(); it != byBand.end(); ++it) {
            m_psAttByBand.insert(it.key(), qBound(0, it.value().toInt(31), 31));
        }
        m_psFeedbackAttDb = m_psAttByBand.value(txBandKeyForHz(m_frequencyHz), 31);
        if (m_psTimer) {
            if (m_psEnabled) m_psTimer->start(); else m_psTimer->stop();
        }
    }
    restoreExtraReceivers(state.extension.value(QStringLiteral("multiRx")).toObject());
    m_mixGain[0].store(m_audioMuted ? 0.0f : m_audioGain);
    m_mixPan[0].store(m_audioPan);
    restoreTxBandState(txBandKeyForHz(txFrequency()));
    publishRx2Geometry();
    publishRealtimeGeometry();
}

RestoredRadioState AnanBackend::currentOperatingState() const
{
    RestoredRadioState state;
    state.rfFrequencyHz = m_frequencyHz;
    state.mode = m_mode;
    state.filterLowHz = m_filterLow;
    state.filterHighHz = m_filterHigh;
    state.sampleRateHz = m_ddcRateHz;
    state.agcMode = m_agcMode;
    state.agcThreshold = qBound(0, qRound((m_agcThresholdDbm + 140.0) / 0.6), 100);
    state.extensionSchemaVersion = 1;
    state.extension.insert(QStringLiteral("rxAgc"),
        QJsonObject{{QStringLiteral("mode"), m_agcMode},
                    {QStringLiteral("thresholdDbm"), m_agcThresholdDbm}});
    state.extension.insert(QStringLiteral("rfGain"),
        QJsonObject{{QStringLiteral("attenuatorDb"), m_autoAtt.operatorLevel()},
                    {QStringLiteral("preamp"), m_preampOn},
                    {QStringLiteral("autoAttMode"), StepAttenuatorController::modeName(m_autoAtt.mode())},
                    {QStringLiteral("autoAttHoldSeconds"), m_autoAttHoldSeconds},
                    {QStringLiteral("autoAttBands"), m_autoAtt.bandLevels()},
                    {QStringLiteral("rxAntenna"), m_rxAntenna},
                    {QStringLiteral("txAntenna"), m_txAntenna}});
    state.extension.insert(QStringLiteral("panDbmRange"),
        QJsonObject{{QStringLiteral("minDbm"), m_panMinDbm},
                    {QStringLiteral("maxDbm"), m_panMaxDbm}});
    state.extension.insert(QStringLiteral("tuningStepHz"), m_tuningStepHz);
    state.extension.insert(QStringLiteral("displayBandwidthHz"),
                           m_displayBandwidthHz > 0.0 ? m_displayBandwidthHz : usableSpanHz(m_ddcRateHz));
    state.extension.insert(QStringLiteral("meterCalibrationTrimDb"), m_meterTrimDefaultDb);
    {
        QJsonObject trims;
        for (auto it = m_meterTrimByKey.cbegin(); it != m_meterTrimByKey.cend(); ++it) {
            trims.insert(it.key(), it.value());
        }
        state.extension.insert(QStringLiteral("meterCalibrationTrims"), trims);
    }
    state.extension.insert(QStringLiteral("txSetpoints"), captureTxSetpoints());
    {
        QJsonObject byBand;
        for (auto it = m_psAttByBand.cbegin(); it != m_psAttByBand.cend(); ++it) {
            byBand.insert(it.key(), it.value());
        }
        state.extension.insert(QStringLiteral("pureSignal"),
            QJsonObject{{QStringLiteral("enabled"), m_psEnabled},
                        {QStringLiteral("autoCal"), m_psAutoCal},
                        {QStringLiteral("autoAtt"), m_psAutoAtt},
                        {QStringLiteral("attByBand"), byBand}});
    }
    {
        QJsonObject byBand;
        for (auto it = m_divByBand.cbegin(); it != m_divByBand.cend(); ++it) {
            byBand.insert(it.key(), QJsonObject{{QStringLiteral("enabled"), it->enabled},
                                                {QStringLiteral("gainDb"), it->gainDb},
                                                {QStringLiteral("phaseDeg"), it->phaseDeg},
                                                {QStringLiteral("reference"), it->reference}});
        }
        state.extension.insert(QStringLiteral("hardwarePtt"),
            QJsonObject{{QStringLiteral("enabled"), m_hwPttEnabled}});
        state.extension.insert(QStringLiteral("diversity"),
            QJsonObject{{QStringLiteral("enabled"), m_divEnabled},
                        {QStringLiteral("gainDb"), m_divGainDb},
                        {QStringLiteral("phaseDeg"), m_divPhaseDeg},
                        {QStringLiteral("reference"), m_divReference},
                        {QStringLiteral("byBand"), byBand}});
    }
    QJsonObject gainBands = m_audioGainBands;
    if (!m_audioBandKey.isEmpty()) {
        // The band the slice is on always saves the level it is playing at.
        gainBands.insert(m_audioBandKey, qRound(100.0 * m_audioGain) / 100.0);
    }
    state.extension.insert(QStringLiteral("rx1Audio"),
        QJsonObject{{QStringLiteral("muted"), m_audioMuted},
                    {QStringLiteral("audioGain"), static_cast<double>(m_audioGain)},
                    {QStringLiteral("audioPan"), m_audioPan},
                    {QStringLiteral("gainBands"), gainBands}});
    state.extension.insert(QStringLiteral("rxDsp"),
        QJsonObject{{QStringLiteral("autoNotch"), m_autoNotch},
                    {QStringLiteral("notches"), notchesJson()},
                    {QStringLiteral("squelchBands"), m_squelchBands},
                    {QStringLiteral("noiseReduction"), m_nrOn},
                    {QStringLiteral("noiseReductionLevel"), m_nrLevel},
                    {QStringLiteral("nnrModel"), m_nnrModel},
                    {QStringLiteral("noiseStagesAfterAgc"), m_noiseStagesAfterAgc},
                    {QStringLiteral("noiseBlanker"), m_nbOn},
                    {QStringLiteral("noiseBlankerLevel"), m_nbLevel}});
    state.extension.insert(QStringLiteral("multiRx"), captureExtraReceivers());
    return state;
}

// ── Connection ──────────────────────────────────────────────────────────────

CommandState AnanBackend::initialCommandState() const
{
    CommandState s;
    s.numAdc = 2;
    s.dither = {true, true, true};
    s.random = {true, true, true};
    s.diversity = m_divEnabled;
    std::array<SliceConfig, 5> slices{};
    slices[0].live = true;
    slices[0].frequencyHz = static_cast<std::int64_t>(m_panCenterHz);
    slices[0].sampleRateHz = m_ddcRateHz;
    slices[0].antennaIndex = 1;
    slices[1].live = m_extra[4].enabled;
    slices[1].frequencyHz = static_cast<std::int64_t>(m_rx2CenterHz);
    slices[1].sampleRateHz = m_ddcRateHz;
    slices[1].antennaIndex = 1; // shared ADC0 antenna/filter path
    s.rxFreqHz[3] = static_cast<std::uint64_t>(m_rx2CenterHz);
    applyAssignment(s, assignDdcs(s, slices));
    s.rxFreqHz[kDdc] = static_cast<std::uint64_t>(m_panCenterHz);
    s.txFreqHz = static_cast<std::uint64_t>(txFrequency());
    s.freqCorrectionFactor = m_freqCalScale;
    const double mhz = m_panCenterHz / 1e6;
    s.hpfBits = alex::computeBpf1(mhz);
    // start() replaces the pre-connect client state. Restore the complete
    // pair here so PureSignal unkey returns to tuned diversity receivers.
    if (s.diversity) {
        s.rxFreqHz[0] = s.rxFreqHz[kDdc];
        s.rxFreqHz[1] = s.rxFreqHz[kDdc];
        s.hpfBitsAdc1 = s.hpfBits;
    }
    s.lpfBitsRx = alex::computeLpf(mhz);
    s.lpfBitsTx = alex::computeLpf(txFrequency() / 1e6);
    const AntennaRouting r = routingFor(m_rxAntenna, 1);
    s.rxAntenna = r.rxAntenna;
    s.rxOnlyAntenna = r.rxOnly;
    s.rxOut = r.rxOut;
    s.txAntenna = m_txAntenna == QLatin1String("ANT2") ? 2
                : m_txAntenna == QLatin1String("ANT3") ? 3 : 1;
    s.rxStepAttn[0] = m_attenuatorDb;
    s.rxPreamp[0] = m_preampOn;
    s.txSamplingRateKhz = 192;
    s.paEnabled = false;
    return s;
}

void AnanBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_connected || m_connecting) {
        return;
    }
    const QHostAddress address(request.host);
    m_radioIpv4 = address.toIPv4Address();
    if (address.isNull()) {
        emit connectionError(QStringLiteral("ANAN: '%1' is not an IPv4 address").arg(request.host));
        return;
    }
    m_serial = request.serial;
    // The crystal error is a property of this radio: load it with the
    // identity and put it into the session's first packets.
    m_freqCalPpb = Hl2FreqCal::loadPpb(RadioSettingsScope(QStringLiteral("anan"), m_serial));
    m_freqCalScale = Hl2FreqCal::scaleForPpb(m_freqCalPpb);
    if (m_freqCalPpb != 0) {
        qCInfo(lcAnan) << "ANAN backend: frequency calibration" << m_freqCalPpb << "ppb, factor"
                       << QString::number(m_freqCalScale, 'f', 9);
    }
    AnanClient::Endpoint endpoint;
    endpoint.address = address;
    endpoint.generalPort = request.params.value(QStringLiteral("anan.generalPort"),
                                                request.port == 0 ? kDiscoveryPort : request.port)
                               .value<quint16>();
    endpoint.portBase = request.params.value(QStringLiteral("anan.portBase"), kPortBase).toInt();

    // The remembered notches go into every DSP's mirror now, before
    // configure() replays it into the fresh channel; publishInitialState()
    // reports them to the GUI, which dropped its markers on disconnect.
    seedNotchesIntoDsps();

    std::string dspError;
    if (!m_dsp.configure(dspConfig(), &dspError)) {
        emit connectionError(QStringLiteral("ANAN DSP: %1").arg(QString::fromStdString(dspError)));
        return;
    }
    m_dsp.setAgc(wdspAgcMode(m_agcMode), 120.0);
    m_dsp.setAgcThreshold(m_agcThresholdDbm);
    m_dsp.setShift(m_frequencyHz - m_panCenterHz);
    m_dsp.setAutoNotch(m_autoNotch);
    applySquelchBand();
    refreshSquelchReferences();
    // Placement and model before the enable, so the net starts where and
    // as the operator left it rather than being flushed into place after.
    m_dsp.setNoiseStagesAfterAgc(m_noiseStagesAfterAgc);
    m_dsp.setNoiseReductionModel(m_nnrModel);
    m_dsp.setNoiseReduction(m_nrOn, m_nrLevel);
    m_dsp.setNoiseBlanker(m_nbOn, m_nbLevel);
    m_dsp.setSpectrumRateFps(m_panFrameRateFps);

    for (int id = 1; id < kSliceCount; ++id) {
        if (m_extra[id].enabled && !configureExtraReceiver(id)) {
            for (int stop = 1; stop < kSliceCount; ++stop) { stopExtraReceiver(stop); }
            emit connectionError(QStringLiteral("ANAN: could not configure restored receiver slices"));
            return;
        }
    }
    publishRx2Geometry();
    const CommandState initial = initialCommandState();
    bool started = false;
    QMetaObject::invokeMethod(m_client.get(), [this, &started, endpoint, initial]() {
        if (m_client->open(static_cast<quint16>(kPortBase))) {
            m_client->setSecondReceiverActive(m_extra[4].enabled);
            started = m_client->start(endpoint, initial);
        }
    }, Qt::BlockingQueuedConnection);
    if (!started) {
        emit connectionError(QStringLiteral("ANAN: could not open the UDP socket or start the radio"));
        return;
    }
    m_connecting = true;
    publishRealtimeGeometry();
    m_rxEnabled.store(true, std::memory_order_release);
    qCInfo(lcAnan) << "ANAN backend: start sent to" << address.toString()
                   << "DDC" << kDdc << "at" << m_panCenterHz << "Hz, rate" << m_ddcRateHz;
}

void AnanBackend::onFirstIq()
{
    if (!m_connecting) {
        return;
    }
    m_connecting = false;
    m_connected = true;
    // Started on the first DDC frame: before it there is no link to describe.
    m_link = LinkStats{};
    m_linkRxPacketsAtLastTick = 0;
    m_txPath.reset();
    m_txPathPublisher.reset();
    m_rttFirstLogged = false;
    m_rttNoReplyLogged = false;
    m_pinger.start(m_radioIpv4);
    m_linkStatsTimer->start();
    emit connected();
    publishInitialState();
}

void AnanBackend::publishLinkStats()
{
    LinkStats s = m_link;
    // Reported from the moment we are connected, even before the client's
    // first one-second window has closed.
    s.reported = true;
    // Proof of life for the heartbeat: datagrams (DDC, status or mic) arrived
    // since the last tick. Status frames keep flowing while keyed.
    s.alive = m_connected && m_link.rxPackets != m_linkRxPacketsAtLastTick;
    m_linkRxPacketsAtLastTick = m_link.rxPackets;
    // Round trip by ICMP echo (IcmpPinger); a reply older than three echoes
    // is not a current measurement.
    const qint64 rttAge = m_pinger.lastReplyAgeMs();
    const bool rttCurrent = rttAge >= 0 && rttAge < 3 * IcmpPinger::kIntervalMs + 500;
    s.rttUs = rttCurrent ? m_pinger.lastRttUs() : -1;
    s.rttMaxUs = m_pinger.maxRttUs();
    s.rttMs = s.rttUs >= 0 ? (s.rttUs + 500) / 1000 : -1;
    if (s.rttUs >= 0 && !m_rttFirstLogged) {
        m_rttFirstLogged = true;
        qCInfo(lcAnan) << "ANAN link: ICMP echo answered, round trip" << s.rttUs << "us";
    } else if (!m_rttNoReplyLogged && IcmpPinger::supported() && m_pinger.replies() == 0
               && m_pinger.sent() >= 5) {
        m_rttNoReplyLogged = true;
        qCInfo(lcAnan) << "ANAN link: no reply to" << m_pinger.sent()
                       << "ICMP echoes; round trip not measurable";
    }
    m_link.rttMs = s.rttMs;
    m_link.rttUs = s.rttUs;
    m_link.rttMaxUs = s.rttMaxUs;
    // 192000 / 240 = 800 DUC datagrams per second (1.25 ms each).
    s.tx = m_txPathPublisher.snapshot(m_txPath, txSessionState() != TxSessionState::Rx,
                                      static_cast<double>(kDucRateHz) / kDucSamplesPerPacket);
    m_link.tx = s.tx;
    emit linkStatsUpdated(s);
}

IRadioBackend::LinkStats AnanBackend::linkStats() const
{
    LinkStats s = m_link;
    s.reported = m_connected;
    return s;
}

void AnanBackend::onConnectTimeout()
{
    if (!m_connecting) {
        return;
    }
    m_connecting = false;
    m_rxEnabled.store(false, std::memory_order_release);
    QMetaObject::invokeMethod(m_client.get(), [client = m_client.get()]() {
        client->close();
    }, Qt::BlockingQueuedConnection);
    emit connectionError(QStringLiteral(
        "ANAN: the radio accepted the start but sent no DDC frames within 2 seconds "
        "(another controller may own it, or the address is wrong)"));
}

void AnanBackend::disconnectRadio()
{
    m_hwPttActive = false;
    m_hwPttLastRaw = false;
    m_hwPttStable = 0;
    if (!m_connected && !m_connecting) {
        return;
    }
    m_connecting = false;
    // Unkey through the controller before the run=0 frame, so PTT off and PA
    // off reach the radio while it is still listening to us.
    m_txSession.onDisconnect();
    m_txTuneActive = false;
    m_rxEnabled.store(false, std::memory_order_release);
    m_connected = false;
    m_linkStatsTimer->stop();
    m_pinger.stop();
    publishOverload();
    QMetaObject::invokeMethod(m_client.get(), [client = m_client.get()]() {
        client->close();   // one run=0 frame, then silence
    }, Qt::BlockingQueuedConnection);
    m_connected = false;
    emit disconnected();
}

void AnanBackend::onStatus(const HighPriorityStatus& status)
{
    handleTxTelemetry(status);
    observeHardwarePtt(status.ptt);
    if (status.adcOverload & 0x01) {
        m_autoAtt.reportOverload();
        if (!m_overloadClock.isValid() || m_overloadClock.elapsed() > 5000) {
            m_overloadClock.restart();
            emit configurationWarning(QStringLiteral(
                "ANAN ADC0 overload: add attenuation"));
        }
    }
}

// ── Initial state ───────────────────────────────────────────────────────────

void AnanBackend::publishInitialState()
{
    MeterDef level;
    level.index = 1;
    level.source = QStringLiteral("SLC");
    level.sourceIndex = 0;
    level.name = QStringLiteral("LEVEL");
    level.unit = QStringLiteral("dBm");
    level.low = -140.0;
    level.high = 0.0;
    level.description = QStringLiteral("Receive signal peak, WDSP with the Thetis Orion MkII offset");
    emit meterDefined(level);
    publishTxMeterDefs();

    RadioDelta radio;
    radio.model = m_model;
    radio.nickname = m_model;
    radio.bandsRaw = QStringLiteral("160m,80m,60m,40m,30m,20m,17m,15m,12m,10m,6m");
    radio.slicesAvailable = 3;
    emit radioChanged(radio);

    SliceDelta slice;
    slice.panId = QString::fromLatin1(kPanId);
    slice.letter = QStringLiteral("A");
    slice.frequency = m_frequencyHz / 1.0e6;
    slice.mode = m_mode;
    slice.filterLow = m_filterLow;
    slice.filterHigh = m_filterHigh;
    slice.agcMode = m_agcMode;
    slice.agcThreshold = m_agcThresholdDbm;
    if (m_agcMode != QLatin1String("off")) {
        slice.agcThresholdGuideDbm = m_dsp.agcThresholdReadbackDb();
        slice.agcHangGuideDbm = m_dsp.agcHangReadbackDb();
    }
    slice.step = m_tuningStepHz;
    slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
    slice.rxAntennaList = rxAntennaNames();
    slice.rxAntenna = m_rxAntenna;
    slice.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("ANT3")};
    slice.txAntenna = m_txAntenna;
    slice.modeList = receiveModeNames();
    slice.audioMute = m_audioMuted;
    slice.audioGain = 100.0 * m_audioGain;
    slice.audioPan = m_audioPan;
    slice.anf = m_dsp.autoNotchActive();
    slice.squelchOn = m_dsp.squelchActive();
    slice.squelchLevel = m_squelchLevel;
    slice.nr = m_dsp.noiseReductionActive();
    slice.nrLevel = m_nrLevel;
    slice.nb = m_nbOn;
    slice.nbLevel = m_nbLevel;
    slice.active = m_activeSlice == 0;
    slice.txSlice = m_txSlice == 0;
    slice.inUse = true;
    emit sliceChanged(0, slice);
    publishTransmitState();
    // Restored host-side state the panels learn only from these status maps:
    // diversity (DIV button and panel) and PureSignal (PS button and badge).
    // Their one-shot queries at wiring time predate this backend, and
    // applyRestoredState() applies the saved values without publishing.
    publishDiversityStatus(kDiversityStatusRequestId);
    publishPureSignalStatus(kPureSignalStatusRequestId);

    publishPanGeometry();
    emit panBandwidthLimitsChanged(QString::fromLatin1(kPanId),
                                   kMinDisplayBandwidthHz / 1.0e6,
                                   usableSpanHz(m_sessionDdcRateHz) / 1.0e6);
    emit panRangeChanged(QString::fromLatin1(kPanId), m_panMinDbm, m_panMaxDbm);
    emit panRfGainInfoChanged(QString::fromLatin1(kPanId), 0, 0, 0, QString());
    emit panAntennaListChanged(QString::fromLatin1(kPanId), rxAntennaNames());
    emit panRxAntennaChanged(QString::fromLatin1(kPanId), m_rxAntenna);
    // The 7000DLE's one preamp relay (Alex 6 m preamp bit) as a two-position
    // control; the step attenuator carries every other front-end level.
    emit panPreampInfoChanged(QString::fromLatin1(kPanId),
                              QStringList{QStringLiteral("OFF"), QStringLiteral("ON")});
    emit panPreampChanged(QString::fromLatin1(kPanId), m_preampOn ? 1 : 0);
    emit panAttenuatorInfoChanged(QString::fromLatin1(kPanId), attenuatorLabels());
    emit panAttenuatorChanged(QString::fromLatin1(kPanId), m_attenuatorDb);
    publishRx2Geometry(true);
    for (int id = 1; id < kSliceCount; ++id) { publishExtraSlice(id); }
    publishSliceAvailability();
    // The remembered notches, as the panadapter markers: RadioModel cleared
    // its TnfModel on disconnect and rebuilds it from these reports.
    for (const NotchRecord& notch : m_notches) {
        NotchDelta applied;
        applied.centerHz = notch.centerHz;
        applied.widthHz = notch.widthHz;
        applied.active = notch.active;
        emit notchChanged(notch.id, applied);
    }
}

// ── Slice control ───────────────────────────────────────────────────────────

void AnanBackend::tune(double hz)
{
    tuneReceiverSlice(0, hz);
}

void AnanBackend::setSliceFrequency(int sliceId, double hz)
{
    tuneReceiverSlice(sliceId, hz);
}

QString AnanBackend::meterTrimKey() const
{
    return txBandKeyForHz(m_frequencyHz) + QLatin1Char('|') + m_rxAntenna;
}

void AnanBackend::refreshMeterTrim()
{
    m_meterCalibrationTrimDb = m_meterTrimByKey.value(meterTrimKey(), m_meterTrimDefaultDb);
    m_rtRx2Trim.store(m_meterTrimByKey.value(
        txBandKeyForHz(m_extra[4].frequency) + QLatin1Char('|') + m_rxAntenna, m_meterTrimDefaultDb));
    refreshSquelchReferences();
}

void AnanBackend::refreshSquelchReferences()
{
    // handleMeter() publishes dbfsToDbm(dbfs) for the primary slice and the
    // extra receivers add the same calibration, attenuation and their own
    // band/antenna trim, so the identical offsets put each squelch threshold
    // on the dBm scale that slice's S-meter shows.
    m_dsp.setSquelchReferenceDb(dbfsToDbm(0.0));
    for (int id = 1; id < kSliceCount; ++id) {
        auto& slice = m_extra[id];
        const double trim = m_meterTrimByKey.value(
            txBandKeyForHz(slice.frequency) + QLatin1Char('|') + m_rxAntenna,
            m_meterTrimDefaultDb);
        slice.dsp.setSquelchReferenceDb(kMeterCalibrationDb + m_attenuatorDb + trim);
    }
}

void AnanBackend::applySquelchBand()
{
    // A band the operator never touched has the squelch OFF at the default
    // threshold: the 6 m gate must not follow the slice down to 40 m.
    const QJsonObject band = m_squelchBands.value(txBandKeyForHz(m_frequencyHz)).toObject();
    m_squelchOn = band.value(QStringLiteral("on")).toBool(false);
    m_squelchLevel = qBound(0, band.value(QStringLiteral("level")).toInt(20), 100);
    m_dsp.setSquelch(m_squelchOn, m_squelchLevel);
}

void AnanBackend::setSliceMode(int sliceId, const QString& mode)
{
    if (sliceId != 0) { setExtraOption(sliceId, "mode", mode); return; }
    if (sliceId != 0) return;
    const QString normalized = mode.trimmed().toUpper();
    if (!receiveModeNames().contains(normalized)) {
        emit configurationWarning(QStringLiteral("Unsupported ANAN receive mode: %1").arg(mode));
        return;
    }
    m_mode = normalized;
    std::tie(m_filterLow, m_filterHigh) = defaultPassbandForMode(m_mode);
    m_dsp.setMode(dspMode(m_mode));
    m_dsp.setFilter(m_filterLow, m_filterHigh);
    SliceDelta delta;
    delta.mode = m_mode;
    delta.filterLow = m_filterLow;
    delta.filterHigh = m_filterHigh;
    delta.anf = m_dsp.autoNotchActive();
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    if (sliceId != 0) { setExtraOption(sliceId, "filter", QVariantList{lowHz, highHz}); return; }
    if (sliceId != 0 || lowHz >= highHz) return;
    m_filterLow = lowHz;
    m_filterHigh = highHz;
    m_dsp.setFilter(lowHz, highHz);
    SliceDelta delta;
    delta.filterLow = lowHz;
    delta.filterHigh = highHz;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    if (sliceId != 0) { setExtraOption(sliceId, "agc", QVariantList{mode, thresholdDb}); return; }
    if (sliceId != 0) return;
    m_agcMode = mode.toLower();
    m_agcThresholdDbm = qBound(-140, thresholdDb, -20);
    m_dsp.setAgc(wdspAgcMode(m_agcMode), 120.0);
    m_dsp.setAgcThreshold(m_agcThresholdDbm);
    SliceDelta delta;
    delta.agcMode = m_agcMode;
    delta.agcThreshold = m_agcThresholdDbm;
    if (m_agcMode != QLatin1String("off")) {
        delta.agcThresholdGuideDbm = m_dsp.agcThresholdReadbackDb();
        delta.agcHangGuideDbm = m_dsp.agcHangReadbackDb();
    }
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceAutoNotch(int sliceId, bool on)
{
    if (sliceId != 0) { setExtraOption(sliceId, "anf", on); return; }
    if (sliceId != 0) return;
    if (WdspChannel::supportsAutoNotch(m_dsp.mode()) && m_dsp.setAutoNotch(on)) {
        m_autoNotch = on;
        emit operatingStateChanged();
    }
    SliceDelta delta;
    delta.anf = m_dsp.autoNotchActive();
    emit sliceChanged(0, delta);
}

void AnanBackend::setSliceSquelch(int sliceId, bool on, int level)
{
    if (sliceId != 0) { setExtraOption(sliceId, "sql", QVariantList{on, level}); return; }
    level = qBound(0, level, 100);
    if (m_dsp.setSquelch(on, level)) {
        m_squelchOn = on;
        m_squelchLevel = level;
        // Remembered for THIS band only; other bands keep their own setting.
        m_squelchBands.insert(txBandKeyForHz(m_frequencyHz), QJsonObject{
            {QStringLiteral("on"), on}, {QStringLiteral("level"), level}});
        emit operatingStateChanged();
    }
    SliceDelta delta;
    delta.squelchOn = m_dsp.squelchActive();
    delta.squelchLevel = m_squelchLevel;
    emit sliceChanged(0, delta);
}

void AnanBackend::setSliceNoiseReduction(int sliceId, bool on, int level)
{
    if (sliceId != 0) { setExtraOption(sliceId, "nr", QVariantList{on, level}); return; }
    if (sliceId != 0) return;
    if (m_dsp.setNoiseReduction(on, level)) {
        m_nrOn = on;
        m_nrLevel = qBound(0, level, 100);
        emit operatingStateChanged();
    }
    // Report what the DSP has, not what was asked: a refused request leaves
    // the button showing the real state.
    SliceDelta delta;
    delta.nr = m_dsp.noiseReductionActive();
    delta.nrLevel = m_nrLevel;
    emit sliceChanged(0, delta);
}

void AnanBackend::setSliceNoiseBlanker(int sliceId, bool on, int level)
{
    if (sliceId != 0) { setExtraOption(sliceId, "nb", QVariantList{on, level}); return; }
    if (sliceId != 0) return;
    m_nbOn = on;
    m_nbLevel = qBound(0, level, 100);
    m_dsp.setNoiseBlanker(m_nbOn, m_nbLevel);
    SliceDelta delta;
    delta.nb = m_nbOn;
    delta.nbLevel = m_nbLevel;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceAudioMute(int sliceId, bool mute)
{
    if (sliceId != 0) { setExtraOption(sliceId, "mute", mute); return; }
    if (sliceId != 0) return;
    m_audioMuted = mute;
    m_mixGain[0].store(mute ? 0.0f : m_audioGain);
    SliceDelta delta;
    delta.audioMute = mute;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceAudioGain(int sliceId, int gainPercent)
{
    if (sliceId != 0) { setExtraOption(sliceId, "gain", gainPercent); return; }
    if (sliceId != 0) return;
    m_audioGain = qBound(0, gainPercent, 100) / 100.0f;
    m_mixGain[0].store(m_audioMuted ? 0.0f : m_audioGain);
    // Remembered for the band the slice is on, and only that band.
    m_audioBandKey = txBandKeyForHz(m_frequencyHz);
    m_audioGainBands.insert(m_audioBandKey, qBound(0, gainPercent, 100) / 100.0);
    SliceDelta delta;
    delta.audioGain = static_cast<double>(qBound(0, gainPercent, 100));
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

bool AnanBackend::applyAudioBand()
{
    const QString key = txBandKeyForHz(m_frequencyHz);
    if (key == m_audioBandKey) { return false; }
    // The band being left keeps the level it was left at; the band being
    // entered recalls its own. One never visited keeps the level the slice
    // arrived with, and owns it from then on.
    if (!m_audioBandKey.isEmpty()) {
        m_audioGainBands.insert(m_audioBandKey, qRound(100.0 * m_audioGain) / 100.0);
    }
    m_audioBandKey = key;
    const QJsonValue remembered = m_audioGainBands.value(key);
    if (remembered.isDouble()) {
        m_audioGain = static_cast<float>(qBound(0.0, remembered.toDouble(), 1.0));
    }
    m_mixGain[0].store(m_audioMuted ? 0.0f : m_audioGain);
    return true;
}

void AnanBackend::setSliceAudioPan(int sliceId, int panPercent)
{
    if (sliceId != 0) { setExtraOption(sliceId, "pan", panPercent); return; }
    if (sliceId != 0) return;
    m_audioPan = qBound(0, panPercent, 100);
    m_mixPan[0].store(m_audioPan);
    SliceDelta delta;
    delta.audioPan = m_audioPan;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::pushAlexAndAntennas()
{
    const AntennaRouting r = routingFor(m_rxAntenna, 1);
    const int tx = m_txAntenna == QLatin1String("ANT2") ? 2
                 : m_txAntenna == QLatin1String("ANT3") ? 3 : 1;
    onClient([r, tx](AnanClient& c) { c.setAntennas(r.rxAntenna, tx, r.rxOnly, r.rxOut); });
}

void AnanBackend::applyRxAntenna(const QString& antenna)
{
    if (!rxAntennaNames().contains(antenna)) return;
    m_rxAntenna = antenna;
    refreshMeterTrim();
    pushAlexAndAntennas();
    publishRx2Geometry();
    for (int id = 1; id < kSliceCount; ++id) { publishExtraSlice(id); }
    emit panRxAntennaChanged(QString::fromLatin1(kPanId), m_rxAntenna);
    SliceDelta delta;
    delta.rxAntenna = m_rxAntenna;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void AnanBackend::setSliceRxAntenna(int sliceId, const QString& antenna)
{
    if (!validSlice(sliceId)) return;
    applyRxAntenna(antenna);
}

// ── Pan control ─────────────────────────────────────────────────────────────

void AnanBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent intent)
{
    if (panId == QLatin1String(kRx2PanId) && m_connected && m_extra[4].enabled) {
        if (!std::isfinite(hz)) { return; }
        if (intent == PanCenterIntent::Drag) {
            const double half = usableSpanHz(m_ddcRateHz) * 0.5 - 12'000.0;
            double lo = 0.0, hi = 61'440'000.0;
            for (int id = 4; id < 8; ++id) {
                if (!validSlice(id)) { continue; }
                lo = std::max(lo, sliceFrequency(id) - half);
                hi = std::min(hi, sliceFrequency(id) + half);
            }
            m_rx2CenterHz = std::clamp(hz, lo, hi);
            refreshReceiverShifts(1);
            const double center = m_rx2CenterHz;
            onClient([center](AnanClient& c) { c.setDdcFrequency(3, static_cast<std::uint64_t>(center)); });
        }
        const double halfView = std::max(0.0, (usableSpanHz(m_ddcRateHz) - m_rtRx2Span.load()) * 0.5);
        m_rx2ViewHz = std::clamp(hz, m_rx2CenterHz - halfView, m_rx2CenterHz + halfView);
        publishRx2Geometry(); emit operatingStateChanged(); return;
    }
    if (panId != QLatin1String(kPanId) || !m_connected || !std::isfinite(hz)) return;
    if (intent == PanCenterIntent::Drag) {
        double lo = 0.0, hi = 61'440'000.0;
        const double half = usableSpanHz(m_ddcRateHz) * 0.5 - 12'000.0;
        if (m_extra[1].enabled || m_extra[2].enabled || m_extra[3].enabled) {
            for (int id = 0; id < 4; ++id) {
                if (!validSlice(id)) { continue; }
                lo = std::max(lo, sliceFrequency(id) - half);
                hi = std::min(hi, sliceFrequency(id) + half);
            }
        }
        m_panCenterHz = std::clamp(hz, lo, hi);
        m_viewCenterHz = 0.0;
        const double center = m_panCenterHz;
        onClient([center](AnanClient& c) { c.setDdcFrequency(kDdc, static_cast<std::uint64_t>(center)); });
        refreshReceiverShifts(0);
    } else {
        // Range intent moves only the viewport inside the flat part of the
        // DDC window; the hardware centre stays put.
        const double usable = usableSpanHz(m_ddcRateHz);
        const double span = m_displayBandwidthHz > 0.0 ? m_displayBandwidthHz : usable;
        const double maxOffset = std::max(0.0, (usable - span) * 0.5);
        m_viewCenterHz = qBound(m_panCenterHz - maxOffset, hz, m_panCenterHz + maxOffset);
    }
    publishRealtimeGeometry();
    publishPanGeometry();
    emit operatingStateChanged();
}

void AnanBackend::setPanBandwidth(const QString& panId, double hz)
{
    if (panId == QLatin1String(kRx2PanId) && m_extra[4].enabled) {
        if (!std::isfinite(hz) || hz <= 0.0) { return; }
        m_rx2SpanHz = qBound(kMinDisplayBandwidthHz, hz, usableSpanHz(m_ddcRateHz));
        const double maxOffset = (usableSpanHz(m_ddcRateHz) - m_rx2SpanHz) * 0.5;
        m_rx2ViewHz = std::clamp(m_rx2ViewHz, m_rx2CenterHz - maxOffset, m_rx2CenterHz + maxOffset);
        publishRx2Geometry(); emit operatingStateChanged(); return;
    }
    if (panId != QLatin1String(kPanId) || hz <= 0.0) return;
    if (m_rateThrottle->isActive()) {
        m_pendingBandwidthHz = hz;   // superseded by any later request
        return;
    }
    applyPanBandwidth(hz);
    m_rateThrottle->start();
}

void AnanBackend::setPanAttenuator(const QString& panId, int step)
{
    if (panId == QLatin1String(kRx2PanId)) { setPanAttenuator(QString::fromLatin1(kPanId), step); return; }
    if (panId != QLatin1String(kPanId)) return;
    // The operator's setting ends any automatic excursion and becomes the
    // floor for this band.
    m_autoAtt.setOperatorLevel(qBound(0, step, 31));
    applyAttenuatorLevel(m_autoAtt.targetLevel());
}

void AnanBackend::applyAttenuatorLevel(int dB)
{
    m_attenuatorDb = qBound(0, dB, 31);
    // The S-meter reading moves with the attenuator; the squelch threshold
    // is in the meter's dBm and must move with it or a stronger attenuator
    // would silently open (or close) every gate.
    refreshSquelchReferences();
    const int level = m_attenuatorDb;
    onClient([level](AnanClient& c) { c.setStepAttenuator(0, level); });
    if (m_extra[4].enabled) { emit panAttenuatorChanged(QString::fromLatin1(kRx2PanId), level); }
    emit panAttenuatorChanged(QString::fromLatin1(kPanId), m_attenuatorDb);
    emit operatingStateChanged();
}

void AnanBackend::setPanPreamp(const QString& panId, int step)
{
    if (panId == QLatin1String(kRx2PanId)) { setPanPreamp(QString::fromLatin1(kPanId), step); return; }
    if (panId != QLatin1String(kPanId)) return;
    m_preampOn = step > 0;
    const bool on = m_preampOn;
    onClient([on](AnanClient& c) { c.setPreamp(on); });
    emit panPreampChanged(QString::fromLatin1(kPanId), m_preampOn ? 1 : 0);
    if (m_extra[4].enabled) { emit panPreampChanged(QString::fromLatin1(kRx2PanId), m_preampOn ? 1 : 0); }
    emit operatingStateChanged();
}

void AnanBackend::onAutoAttTick()
{
    if (!m_connected) {
        return;
    }
    // The DSP's full-scale count cross-checks the status bit: a DDC that is
    // decimating a clipped ADC shows it as samples pinned at the rail.
    if (m_dsp.takeClippedSamples() > 0) {
        m_autoAtt.reportOverload();
    }
    m_autoAtt.setKeyed(m_txSession.state() != TxSessionState::Rx);
    const bool changed = m_autoAtt.tick(QDateTime::currentMSecsSinceEpoch());
    publishOverload();
    if (changed) {
        qCInfo(lcAnan) << "auto-attenuation:" << m_attenuatorDb << "->" << m_autoAtt.targetLevel()
                       << "dB (" << StepAttenuatorController::modeName(m_autoAtt.mode())
                       << ", counter" << m_autoAtt.counter() << ")";
        applyAttenuatorLevel(m_autoAtt.targetLevel());
    }
}

void AnanBackend::publishOverload()
{
    int level = 0;
    switch (m_autoAtt.overloadLevel()) {
    case OverloadLevel::None: level = 0; break;
    case OverloadLevel::Yellow: level = 1; break;
    case OverloadLevel::Red: level = 2; break;
    }
    if (!m_connected) {
        level = 0;
    }
    if (level == m_overloadLevelPublished) {
        return;
    }
    m_overloadLevelPublished = level;
    RadioDelta delta;
    delta.adcOverload = level;
    emit radioChanged(delta);
}

void AnanBackend::setPanFrameRate(const QString& panId, int fps)
{
    if (panId == QLatin1String(kRx2PanId) && m_extra[4].enabled) {
        m_rx2Fps = qBound(1, fps, 76); m_extra[4].dsp.setSpectrumRateFps(m_rx2Fps);
        emit operatingStateChanged(); return;
    }
    if (panId != QLatin1String(kPanId)) return;
    m_panFrameRateFps = qBound(1, fps, 76);
    m_dsp.setSpectrumRateFps(m_panFrameRateFps);
}

void AnanBackend::invokeExtension(const QString& ns, const QString& verb,
                                  quint64 requestId, const QVariant& arg)
{
    if (ns == QLatin1String("anan") && verb == QLatin1String("panDbmRange")) {
        const QVariantMap in = arg.toMap();
        const double lo = in.value(QStringLiteral("minDbm"), m_panMinDbm).toDouble();
        const double hi = in.value(QStringLiteral("maxDbm"), m_panMaxDbm).toDouble();
        if (lo < hi) {
            m_panMinDbm = lo;
            m_panMaxDbm = hi;
            emit operatingStateChanged();
        }
        emit extensionResult(requestId, true);
        return;
    }
    // A number trims the CURRENT band|antenna; a map {key, trimDb} trims a
    // named key (empty key = current); {default: x} sets the fallback.
    if (ns == QLatin1String("anan") && verb == QLatin1String("meterCalibrationTrimDb")) {
        if (arg.canConvert<QVariantMap>() && arg.typeId() == QMetaType::QVariantMap) {
            const QVariantMap in = arg.toMap();
            if (in.contains(QStringLiteral("default"))) {
                m_meterTrimDefaultDb = qBound(-30.0, in.value(QStringLiteral("default")).toDouble(), 30.0);
            }
            if (in.contains(QStringLiteral("trimDb"))) {
                QString key = in.value(QStringLiteral("key")).toString();
                if (key.isEmpty()) key = meterTrimKey();
                m_meterTrimByKey.insert(key, qBound(-30.0, in.value(QStringLiteral("trimDb")).toDouble(), 30.0));
            }
        } else {
            m_meterTrimByKey.insert(meterTrimKey(), qBound(-30.0, arg.toDouble(), 30.0));
        }
        refreshMeterTrim();
        emit operatingStateChanged();
        emit extensionResult(requestId, m_meterCalibrationTrimDb);
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("meterCalibrationTrimQuery")) {
        emit extensionResult(requestId, QVariantMap{
            {QStringLiteral("key"), meterTrimKey()},
            {QStringLiteral("trimDb"), m_meterCalibrationTrimDb},
            {QStringLiteral("default"), m_meterTrimDefaultDb}});
        return;
    }
    // Radio-level noise-stage preferences from Radio Setup. Both reply with
    // the value in force, which for the model is whatever slot WDSP took.
    if (ns == QLatin1String("anan") && verb == QLatin1String("nnrModel")) {
        const int wanted = qBound(0, arg.toInt(), WdspChannel::noiseReductionModelCount() - 1);
        m_dsp.setNoiseReductionModel(wanted);
        m_nnrModel = m_dsp.noiseReductionModel();
        for (int id = 1; id < kSliceCount; ++id) { m_extra[id].dsp.setNoiseReductionModel(m_nnrModel); }
        emit operatingStateChanged();
        emit extensionResult(requestId, m_nnrModel);
        return;
    }
    // The model's calibrated drive for the band (RadioModel::calibratedPowerDrive
    // through the per-radio TxPowerCalibrationStore). Same verbs and semantics
    // as the SunSDR's; the byte follows at once when a session is live.
    if (ns == QLatin1String("anan")
        && (verb == QLatin1String("txHardwareDrivePercent")
            || verb == QLatin1String("tuneHardwareDrivePercent"))) {
        bool ok = false;
        const int requested = arg.toInt(&ok);
        if (!ok || requested < 0 || requested > 100) {
            if (requestId != 0) emit extensionError(requestId, QStringLiteral("Invalid calibrated drive"));
            return;
        }
        if (verb == QLatin1String("txHardwareDrivePercent")) {
            m_txDriveHardwarePercent = requested;
            m_txDriveCalibrated = true;
            applyLiveDrive();
        } else {
            m_txTuneHardwarePercent = requested;
        }
        if (requestId != 0) emit extensionResult(requestId, requested);
        return;
    }
    // PureSignal control: {enabled, autoCal, autoAtt, feedbackAttDb,
    // action: "calibrate" | "reset"}; every field optional. Replies with the
    // status map, and the same map goes out unsolicited every 250 ms under
    // kPureSignalStatusRequestId while enabled.
    if (ns == QLatin1String("anan") && verb == QLatin1String("pureSignal")) {
        const QVariantMap in = arg.toMap();
        if (in.contains(QStringLiteral("enabled"))) {
            m_psEnabled = in.value(QStringLiteral("enabled")).toBool();
            if (m_psTimer) {
                if (m_psEnabled) m_psTimer->start(); else m_psTimer->stop();
            }
            if (!m_psEnabled && m_psArmed) pureSignalDisarm();
        }
        if (in.contains(QStringLiteral("autoCal"))) m_psAutoCal = in.value(QStringLiteral("autoCal")).toBool();
        if (in.contains(QStringLiteral("autoAtt"))) m_psAutoAtt = in.value(QStringLiteral("autoAtt")).toBool();
        if (in.contains(QStringLiteral("feedbackAttDb"))) {
            m_psFeedbackAttDb = qBound(0, in.value(QStringLiteral("feedbackAttDb")).toInt(), 31);
            m_psAttByBand.insert(txBandKeyForHz(m_frequencyHz), m_psFeedbackAttDb);
            const int att = m_psFeedbackAttDb;
            onClient([att](AnanClient& c) { c.setPureSignalFeedbackAtt(att); });
        }
        const QString action = in.value(QStringLiteral("action")).toString();
        if (WdspChannel* ch = m_txDsp.wdsp(); ch && m_psEnabled) {
            if (action == QLatin1String("calibrate")) {
                ch->pureSignalControl(false, true, false, false);     // one-shot
            } else if (action == QLatin1String("reset")) {
                ch->pureSignalControl(true, false, false, false);     // clear the correction
            } else if (in.contains(QStringLiteral("autoCal")) || in.contains(QStringLiteral("enabled"))) {
                applyPureSignalToChannel();
            }
        }
        emit operatingStateChanged();
        publishPureSignalStatus(requestId);
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("pureSignalQuery")) {
        publishPureSignalStatus(requestId);
        return;
    }
    // Diversity receive: {enabled, gainDb, phaseDeg, reference}; every field
    // optional. Replies with the status map, which also goes out unsolicited
    // under kDiversityStatusRequestId on every change.
    if (ns == QLatin1String("anan") && verb == QLatin1String("diversity")) {
        const QVariantMap in = arg.toMap();
        if (in.contains(QStringLiteral("enabled"))) m_divEnabled = in.value(QStringLiteral("enabled")).toBool();
        if (in.contains(QStringLiteral("gainDb"))) {
            m_divGainDb = qBound(-27.0, in.value(QStringLiteral("gainDb")).toDouble(), 27.0);
        }
        if (in.contains(QStringLiteral("phaseDeg"))) {
            m_divPhaseDeg = std::remainder(in.value(QStringLiteral("phaseDeg")).toDouble(), 360.0);
        }
        if (in.contains(QStringLiteral("reference"))) {
            m_divReference = in.value(QStringLiteral("reference")).toInt() == 1 ? 1 : 0;
        }
        rememberDiversityForBand();
        applyDiversity();
        emit operatingStateChanged();
        publishDiversityStatus(requestId);
        if (requestId != kDiversityStatusRequestId) publishDiversityStatus(kDiversityStatusRequestId);
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("diversityQuery")) {
        publishDiversityStatus(requestId);
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("hardwarePtt")) {
        const QVariantMap in = arg.toMap();
        if (in.contains(QStringLiteral("enabled"))) {
            setHardwarePttEnabled(in.value(QStringLiteral("enabled")).toBool(), /*persist=*/true);
        }
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("enabled"), m_hwPttEnabled}});
        }
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("hardwarePttQuery")) {
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("enabled"), m_hwPttEnabled}});
        }
        return;
    }
    // Host frequency calibration, the HL2's contract: set persists, set_live
    // applies without touching the store (the page trims at auto-repeat
    // speed and commits once), get reports the state.
    if (ns == QLatin1String("anan") && verb == QLatin1String("freqcal.set")) {
        applyFreqCalPpb(arg.toInt(), /*persist=*/true);
        if (requestId != 0) emit extensionResult(requestId, QVariant(m_freqCalPpb));
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("freqcal.set_live")) {
        applyFreqCalPpb(arg.toInt(), /*persist=*/false);
        if (requestId != 0) emit extensionResult(requestId, QVariant(m_freqCalPpb));
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("freqcal.get")) {
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{
                {QStringLiteral("ppb"), m_freqCalPpb},
                {QStringLiteral("effectiveClockHz"), kNominalClockHz * (1.0 + m_freqCalPpb / 1.0e9)},
                {QStringLiteral("nominalClockHz"), kNominalClockHz},
                {QStringLiteral("scale"), m_freqCalScale}});
        }
        return;
    }
    // Radio network address: {ip: "0.0.0.0" for DHCP, or a dotted IPv4}.
    // Writes the radio's EEPROM through the Protocol 2 set-IP broadcast and
    // resets it; this session ends when the stream stops, and the operator
    // reconnects from the radio list (discovery, or Connect by IP).
    if (ns == QLatin1String("anan") && verb == QLatin1String("setRadioIp")) {
        const QVariantMap in = arg.toMap();
        const QHostAddress ip(in.value(QStringLiteral("ip")).toString().trimmed());
        std::array<std::uint8_t, 6> mac{};
        QString error;
        bool ok = false;
        if (!AnanDiscovery::serialToMac(m_serial, mac)) {
            error = QStringLiteral("radio MAC unknown (%1)").arg(m_serial);
        } else if (ip.protocol() != QAbstractSocket::IPv4Protocol) {
            error = QStringLiteral("'%1' is not an IPv4 address").arg(in.value(QStringLiteral("ip")).toString());
        } else {
            ok = AnanDiscovery::broadcastSetIp(mac, ip, &error);
        }
        const bool dhcp = ip.toIPv4Address() == 0;
        if (ok) {
            qCWarning(lcAnan) << "ANAN: radio" << m_serial << "told to use"
                              << (dhcp ? QStringLiteral("DHCP") : ip.toString())
                              << "- it resets now; reconnect from the radio list";
            emit configurationWarning(dhcp
                ? QStringLiteral("The ANAN is resetting to take a DHCP address. Reconnect it from the radio list once it reappears.")
                : QStringLiteral("The ANAN is resetting to %1. Reconnect it from the radio list once it reappears.").arg(ip.toString()));
        }
        emit extensionResult(requestId, QVariantMap{{QStringLiteral("ok"), ok},
                                                    {QStringLiteral("error"), error},
                                                    {QStringLiteral("dhcp"), dhcp},
                                                    {QStringLiteral("ip"), ip.toString()}});
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("autoAttMode")) {
        m_autoAtt.setMode(StepAttenuatorController::modeFromName(arg.toString(), m_autoAtt.mode()));
        if (m_autoAtt.targetLevel() != m_attenuatorDb) {
            applyAttenuatorLevel(m_autoAtt.targetLevel());
        }
        emit operatingStateChanged();
        emit extensionResult(requestId, StepAttenuatorController::modeName(m_autoAtt.mode()));
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("autoAttHoldSeconds")) {
        m_autoAttHoldSeconds = qBound(1, arg.toInt(), 60);
        StepAttenuatorController::Config cfg = m_autoAtt.config();
        cfg.undoDelaySec = m_autoAttHoldSeconds;
        cfg.adaptiveHoldMs = m_autoAttHoldSeconds * 1000;
        m_autoAtt.setConfig(cfg);
        emit operatingStateChanged();
        emit extensionResult(requestId, m_autoAttHoldSeconds);
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("noiseStagesAfterAgc")) {
        if (m_dsp.setNoiseStagesAfterAgc(arg.toBool())) {
            m_noiseStagesAfterAgc = arg.toBool();
            for (int id = 1; id < kSliceCount; ++id) { m_extra[id].dsp.setNoiseStagesAfterAgc(m_noiseStagesAfterAgc); }
            emit operatingStateChanged();
        }
        emit extensionResult(requestId, m_noiseStagesAfterAgc);
        return;
    }
    emit extensionError(requestId, QStringLiteral("ANAN: unsupported extension %1.%2").arg(ns, verb));
}

// ── DSP outputs ─────────────────────────────────────────────────────────────

double AnanBackend::spectrumDisplayOffsetDb(double sampleRateHz, int fftSize,
                                            int attenuatorDb, double trimDb) noexcept
{
    return HostSpectrumCalibration::densityOffsetDb(sampleRateHz, fftSize,
        kDisplayCalibrationDb, attenuatorDb, trimDb);
}

double AnanBackend::dbfsToDbm(double dbfs) const noexcept
{
    // WDSP's full-scale-referenced reading + the Thetis Orion MkII offset +
    // the engaged step attenuation (console.cs:46824 adds rx1_attenuator_data)
    // + the operator's trim.
    return dbfs + kMeterCalibrationDb + m_attenuatorDb + m_meterCalibrationTrimDb;
}

void AnanBackend::handleAudio(const std::vector<float>& pcm)
{
    // While MON owns the RX audio bus during TX, the receiver's frames (all
    // zeros — see below) must not be emitted at all: interleaving them with
    // the monitor blocks would stretch the monitor out with silence.
    if (m_txMuteRx.load(std::memory_order_acquire)
        && m_txMonitorOn.load(std::memory_order_acquire)) {
        return;
    }
    const bool silenced = rxAudioSilenced();   // keyed, or settling after unkey
    if (!silenced) { emit sliceAudioFrameReady(0, floatBytes(pcm)); }
    m_audioMix.assign(pcm.size(), 0.0f);
    // While keyed the receiver still runs (the spectrum stays useful) but
    // its audio is silenced: what the ADC hears with the T/R relay over
    // is the transmitter, and that must not reach the speakers. Silenced a
    // little past unkey too, while the receiver settles (kRxSettleAfterUnkey).
    if (!silenced) {
        const float gain = m_mixGain[0].load();
        const int pan = m_mixPan[0].load();
        const float left = gain * (pan <= 50 ? 1.0f : (100 - pan) / 50.0f);
        const float right = gain * (pan >= 50 ? 1.0f : pan / 50.0f);
        for (std::size_t i = 0; i + 1 < m_audioMix.size(); i += 2) {
            m_audioMix[i] = pcm[i] * left;
            m_audioMix[i + 1] = pcm[i + 1] * right;
        }
    }
    mixExtraAudio(m_audioMix);
    emit audioFrameReady(floatBytes(m_audioMix));
}

// The analyzer spans the whole DDC rate; only the displayed slice of the
// flat region goes out, centred on the viewport (the SunSDR slicing rule).
void AnanBackend::handleSpectrum(const std::vector<float>& binsDbfs)
{
    // While keyed the pan shows the transmitted signal (onTxSpectrumTick),
    // not the receiver behind the thrown relay.
    if (m_txMuteRx.load(std::memory_order_acquire)) return;
    const int nativeCount = static_cast<int>(binsDbfs.size());
    if (nativeCount < 4) return;
    const double rate = static_cast<double>(m_rtRateHz.load(std::memory_order_acquire));
    const double panCenter = m_rtPanCenterHz.load(std::memory_order_acquire);
    const double viewCenterStored = m_rtViewCenterHz.load(std::memory_order_acquire);
    const double viewCenter = viewCenterStored > 0.0 ? viewCenterStored : panCenter;
    const double span = m_rtDisplayBandwidthHz.load(std::memory_order_acquire);
    int displayCount = qRound(nativeCount * span / rate);
    displayCount = qBound(2, displayCount, nativeCount);
    if ((displayCount & 1) != 0) --displayCount;
    const double firstF = nativeCount * 0.5
        + (viewCenter - panCenter) * nativeCount / rate
        - displayCount * 0.5;
    const int first = qBound(0, qRound(firstF), nativeCount - displayCount);
    // Thetis' panadapter scale (see kDisplayCalibrationDb): dBm/Hz with the
    // display offset, the engaged attenuation and the operator's trim.
    const double offset = spectrumDisplayOffsetDb(rate, nativeCount, m_attenuatorDb,
                                                  m_meterCalibrationTrimDb);
    m_spectrumScratch.resize(static_cast<std::size_t>(displayCount));
    for (int i = 0; i < displayCount; ++i) {
        m_spectrumScratch[static_cast<std::size_t>(i)] =
            static_cast<float>(binsDbfs[static_cast<std::size_t>(first + i)] + offset);
    }
    traceSpectrumLevel(m_spectrumScratch);
    emit spectrumFrameReady(0, floatBytes(m_spectrumScratch));

    // The waterfall gets the WHOLE usable DDC span, not the displayed crop,
    // exactly as the SunSDR feeds its native waterfall from the full 312.5 kHz.
    // Rows synthesised from the displayed spectrum only cover what was on
    // screen, so a zoom out had nothing to show beyond the old edges and the
    // waterfall looked redrawn from scratch (KK68 bench 2026-09-14). With
    // full-span rows the widget's stamped history holds everything the DDC
    // saw, and a zoom within one DDC rate reveals it; only a rate switch
    // still starts the outer band fresh, because the radio never sent it.
    const double usableHz = usableSpanHz(static_cast<int>(rate));
    int usableCount = qRound(nativeCount * usableHz / rate);
    usableCount = qBound(2, usableCount, nativeCount);
    if ((usableCount & 1) != 0) --usableCount;
    const int usableFirst = qBound(0, (nativeCount - usableCount) / 2, nativeCount - usableCount);
    m_waterfallScratch.resize(static_cast<std::size_t>(usableCount));
    for (int i = 0; i < usableCount; ++i) {
        m_waterfallScratch[static_cast<std::size_t>(i)] =
            static_cast<float>(binsDbfs[static_cast<std::size_t>(usableFirst + i)] + offset);
    }
    const double frameCenterMhz = panCenter / 1.0e6;
    const double frameBandwidthMhz = usableCount * (rate / nativeCount) / 1.0e6;
    QMetaObject::invokeMethod(this, [this, frameCenterMhz, frameBandwidthMhz]() {
        setProperty("waterfallFrameCenterMhz", frameCenterMhz);
        setProperty("waterfallFrameBandwidthMhz", frameBandwidthMhz);
        setProperty("waterfallFrameCenterMhz.0", frameCenterMhz);
        setProperty("waterfallFrameBandwidthMhz.0", frameBandwidthMhz);
    }, Qt::QueuedConnection);
    emit waterfallRowReady(0, floatBytes(m_waterfallScratch));
}

// Bench evidence for a level that pulses (KK68, 2026-09-14): every 100 ms
// the median of the displayed bins is kept, and every two seconds one line
// carries the twenty medians. A once-per-second pulse in the DDC data shows
// as a period-10 pattern in that line; a display-only effect shows nothing.
// One line per two seconds, always on, aether.anan at info.
void AnanBackend::traceSpectrumLevel(const std::vector<float>& bins)
{
    if (bins.size() < 16) return;
    if (!m_traceClock.isValid()) m_traceClock.start();
    const qint64 now = m_traceClock.elapsed();
    std::vector<float> sample;
    sample.reserve(bins.size() / 8 + 1);
    for (std::size_t i = 0; i < bins.size(); i += 8) sample.push_back(bins[i]);
    std::nth_element(sample.begin(), sample.begin() + sample.size() / 2, sample.end());
    const float median = sample[sample.size() / 2];
    m_traceWindowSum += median;
    ++m_traceWindowCount;
    if (now - m_traceWindowStartMs >= 100) {
        m_traceMedians.push_back(m_traceWindowSum / std::max(1, m_traceWindowCount));
        m_traceWindowSum = 0.0f;
        m_traceWindowCount = 0;
        m_traceWindowStartMs = now;
    }
    if (m_traceMedians.size() >= 20) {
        QString line;
        float lo = 1e9f, hi = -1e9f;
        for (float v : m_traceMedians) {
            line += QString::number(static_cast<double>(v), 'f', 1) + QLatin1Char(' ');
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        qCInfo(lcAnan) << "spectrum floor trace (median dBm per 100 ms, 2 s):" << line.trimmed()
                       << "swing" << QString::number(static_cast<double>(hi - lo), 'f', 1) << "dB"
                       << "att" << m_attenuatorDb;
        m_traceMedians.clear();
    }
}

void AnanBackend::handleMeter(float dbfs)
{
    const double dbm = qBound(-140.0, dbfsToDbm(dbfs), 0.0);
    if (!m_haveSMeter) {
        m_sMeterDbm = dbm;
        m_haveSMeter = true;
    } else {
        const double alpha = dbm > m_sMeterDbm ? 0.55 : 0.18;
        m_sMeterDbm = alpha * dbm + (1.0 - alpha) * m_sMeterDbm;
    }
    if (m_meterClock.isValid() && m_meterClock.elapsed() < kMeterPublishIntervalMs) return;
    m_meterClock.restart();
    emit meterUpdate(QStringLiteral("SLC0:LEVEL"), m_sMeterDbm);
}

// ── Static helpers ──────────────────────────────────────────────────────────

WdspChannel::Mode AnanBackend::dspMode(const QString& mode)
{
    if (mode == QLatin1String("LSB")) return WdspChannel::Mode::Lsb;
    if (mode == QLatin1String("USB")) return WdspChannel::Mode::Usb;
    if (mode == QLatin1String("DSB")) return WdspChannel::Mode::Dsb;
    if (mode == QLatin1String("CWL")) return WdspChannel::Mode::Cwl;
    if (mode == QLatin1String("CW") || mode == QLatin1String("CWU")) return WdspChannel::Mode::Cwu;
    if (mode == QLatin1String("AM")) return WdspChannel::Mode::Am;
    if (mode == QLatin1String("SAM")) return WdspChannel::Mode::Sam;
    if (mode == QLatin1String("FM") || mode == QLatin1String("NFM")) return WdspChannel::Mode::Fm;
    if (mode == QLatin1String("DIGU")) return WdspChannel::Mode::Digu;
    if (mode == QLatin1String("DIGL")) return WdspChannel::Mode::Digl;
    return WdspChannel::Mode::Usb;
}

std::pair<int, int> AnanBackend::defaultPassbandForMode(const QString& mode)
{
    if (mode == QLatin1String("USB"))  return {100, 2900};
    if (mode == QLatin1String("LSB"))  return {-2900, -100};
    if (mode == QLatin1String("DIGU")) return {150, 3000};
    if (mode == QLatin1String("DIGL")) return {-3000, -150};
    if (mode == QLatin1String("CW") || mode == QLatin1String("CWU")
        || mode == QLatin1String("CWL")) return {-250, 250};
    if (mode == QLatin1String("AM") || mode == QLatin1String("SAM")
        || mode == QLatin1String("DSB")) return {-3000, 3000};
    if (mode == QLatin1String("FM") || mode == QLatin1String("NFM")) return {-8000, 8000};
    return {100, 2900};
}

const QStringList& AnanBackend::receiveModeNames()
{
    static const QStringList modes{
        QStringLiteral("LSB"), QStringLiteral("USB"), QStringLiteral("DSB"),
        QStringLiteral("CW"), QStringLiteral("CWL"), QStringLiteral("CWU"),
        QStringLiteral("AM"), QStringLiteral("SAM"),
        QStringLiteral("FM"), QStringLiteral("NFM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL")};
    return modes;
}

int AnanBackend::wdspAgcMode(const QString& mode)
{
    return mode == QLatin1String("off") ? 0
         : mode == QLatin1String("slow") ? 2
         : mode == QLatin1String("fast") ? 4 : 3;
}

QByteArray AnanBackend::floatBytes(const std::vector<float>& values)
{
    return QByteArray(reinterpret_cast<const char*>(values.data()),
                      static_cast<qsizetype>(values.size() * sizeof(float)));
}

} // namespace AetherSDR::anan
