// =================================================================
// src/core/backends/anan/AnanBackend_Tx.cpp  (AetherSunSDR)
// =================================================================
//
// The transmit half of AnanBackend: the seam verbs (key, tune, power,
// filter, mic, monitor, processor, TX audio), the session controller's
// transport and runtime hooks, the DUC pacer thread, the per-band
// setpoint persistence and the PA forward/reverse telemetry.
//
// Shape and timing discipline follow sunsdr::SunSdrBackend's TX path,
// which is the certified host-modulated transmitter in this tree: one
// serialized session controller owns every keying edge, IQ is admitted
// only after the control transaction has committed, and the pacer thread
// holds absolute QPC deadlines under MMCSS "Pro Audio" priority. The
// DUC wire facts (240 samples, 192 kHz, port 1029, int24) come from
// docs/anan/PROTOCOL_LEDGER.md; the PA bridge triplet is Thetis's for
// the Orion MkII via NereusSDR PaTelemetryScaling.
//
// Modification history (AetherSunSDR):
//   2026-09-14 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. Phase A4.
// =================================================================

#include "AnanBackend.h"

#include "core/LogManager.h"
#include "core/backends/MeterDef.h"
#include "core/backends/RadioDelta.h"
#include "core/backends/SliceDelta.h"

#include <QJsonObject>
#include <QMetaObject>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>
#include <QDateTime>
#include <QTimer>
#include <cstring>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <avrt.h>
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")
#endif

namespace AetherSDR::anan {
namespace {

struct BandDef {
    const char* name;
    double lowMhz;
    double highMhz;
};

// The same band identities SunSDR keys its transmit setpoints on, so the
// two families' memories read alike.
constexpr BandDef kTxBands[] = {
    {"160m", 1.8, 2.0},   {"80m", 3.5, 4.0},    {"60m", 5.25, 5.45},
    {"40m", 7.0, 7.3},    {"30m", 10.1, 10.15}, {"20m", 14.0, 14.35},
    {"17m", 18.068, 18.168}, {"15m", 21.0, 21.45}, {"12m", 24.89, 24.99},
    {"10m", 28.0, 29.7},  {"6m", 50.0, 54.0},
};

// From Thetis console.cs computeAlexFwdPower [v2.10.3.x], case ANAN7000D
// (shared with the G2 / Velina Pro 3 / Red Pitaya rows):
//   bridge_volt = 0.12, refvoltage = 5.0, adc_cal_offset = 32
// The ORIONMKII / ANAN8000D row is 0.08 / 5.0 / 18. This codec ran on that
// row until 2026-09-15 and read 1.5x the LP-500 (ADC 2689: 132.9 W against
// the meter's 88.9 W; the 7000DLE row gives 87.7 W). Both models announce
// the same Orion MkII board, so an 8000DLE needs a model switch here.
constexpr double kBridgeVolt = 0.12;
constexpr double kRefVoltage = 5.0;
constexpr int kAdcCalOffset = 32;
// Thetis computeRefPower, ANAN7000D row: the reflected detector has its own
// bridge constant (0.7 on 6 m) and its own ADC offset.
constexpr double kRevBridgeVolt = 0.15;
constexpr double kRevBridgeVolt6m = 0.7;
constexpr int kRevAdcCalOffset = 28;

// The ADC offsets above are the Thetis reference radio's unkeyed readings.
// KK68's 7000DLE idles at 12 forward / 7 reflected (every log since
// 2026-09), so the fixed 32 / 28 threw away most of a low-SWR reflected
// reading: 42 counts at 75 W on 20 m became 14, and every matched antenna
// floored to exactly 1.0. The backend learns each detector's zero from the
// radio's own unkeyed status packets (learnIdleDetectorAdc) and the Thetis
// constants only seed it. Idle readings sit in the tens of counts; a sample
// above this is the tail of a key-down, not a zero.
constexpr double kIdleAdcCeiling = 200.0;
constexpr double kIdleAdcAlpha = 0.05;

double bridgeWatts(std::uint16_t raw, double bridgeVolt, double offset) noexcept
{
    // From Thetis console.cs:25056-25071 [v2.10.3.13]: volts and watts
    // are floored at zero.
    double volts = (static_cast<double>(raw) - offset) / 4095.0 * kRefVoltage;
    if (volts < 0.0) volts = 0.0;
    double watts = (volts * volts) / bridgeVolt;
    if (watts < 0.0) watts = 0.0;
    return watts;
}

TxIntentSource intentFor(BackendKeyingSource source) noexcept
{
    switch (source) {
    case BackendKeyingSource::UiMox: return TxIntentSource::UiMox;
    case BackendKeyingSource::Tune: return TxIntentSource::Tune;
    case BackendKeyingSource::Cat: return TxIntentSource::Cat;
    case BackendKeyingSource::Tci: return TxIntentSource::Tci;
    case BackendKeyingSource::HardwarePtt: return TxIntentSource::HardwarePtt;
    case BackendKeyingSource::DigitalAudio: return TxIntentSource::DigitalAudio;
    }
    return TxIntentSource::UiMox;
}

} // namespace

// ── Setpoints ───────────────────────────────────────────────────────────────

QString AnanBackend::txBandKeyForHz(double hz)
{
    const double mhz = hz / 1.0e6;
    for (const BandDef& band : kTxBands) {
        if (mhz >= band.lowMhz && mhz <= band.highMhz) {
            return QString::fromLatin1(band.name);
        }
    }
    return QStringLiteral("GEN");
}

std::uint8_t AnanBackend::driveByteForPercent(int percent) noexcept
{
    // High-priority [345] is 0..255 and the PA follows it monotonically.
    // Linear for now: the LP-500 calibration workflow is where this becomes
    // a per-band curve, as it did for the SunSDR.
    return static_cast<std::uint8_t>(std::lround(std::clamp(percent, 0, 100) * 2.55));
}

void AnanBackend::captureTxBandState()
{
    m_txBandSettings.insert(m_txBandKey, QJsonObject{
        {QStringLiteral("drivePercent"), m_txDrivePercent},
        {QStringLiteral("tunePercent"), m_txTunePercent},
        {QStringLiteral("filterLowHz"), m_txFilterLowHz},
        {QStringLiteral("filterHighHz"), m_txFilterHighHz},
        {QStringLiteral("micGain"), m_txMicGain},
        {QStringLiteral("monitorEnabled"), m_txMonitorEnabled},
        {QStringLiteral("monitorLevel"), m_txMonitorLevel},
        {QStringLiteral("processorEnabled"), m_txProcessorEnabled},
        {QStringLiteral("processorLevel"), m_txProcessorLevel},
    });
}

void AnanBackend::restoreTxBandState(const QString& key)
{
    m_txBandKey = key;
    const QJsonObject saved = m_txBandSettings.value(key);
    m_txDrivePercent = qBound(0, saved.value(QStringLiteral("drivePercent")).toInt(10), 100);
    m_txTunePercent = qBound(0, saved.value(QStringLiteral("tunePercent")).toInt(10), 100);
    // The calibrated percents are the model's to hand over per band; until it
    // does, drive is 1:1 with the setpoint.
    m_txDriveHardwarePercent = m_txDrivePercent;
    m_txTuneHardwarePercent = m_txTunePercent;
    m_txDriveCalibrated = false;
    m_txFilterLowHz = saved.value(QStringLiteral("filterLowHz")).toInt(100);
    m_txFilterHighHz = saved.value(QStringLiteral("filterHighHz")).toInt(3000);
    if (m_txFilterLowHz >= m_txFilterHighHz) {
        m_txFilterLowHz = 100;
        m_txFilterHighHz = 3000;
    }
    m_txMicGain = qBound(0, saved.value(QStringLiteral("micGain")).toInt(50), 100);
    m_txMonitorEnabled = saved.value(QStringLiteral("monitorEnabled")).toBool(false);
    m_txMonitorLevel = qBound(0, saved.value(QStringLiteral("monitorLevel")).toInt(0), 100);
    applyTxMonitor();
    m_txProcessorEnabled = saved.value(QStringLiteral("processorEnabled")).toBool(false);
    m_txProcessorLevel = qBound(0, saved.value(QStringLiteral("processorLevel")).toInt(0), 100);
}

void AnanBackend::restoreTxSetpoints(const QJsonObject& txSetpoints)
{
    m_txBandSettings.clear();
    const QJsonObject bands = txSetpoints.value(QStringLiteral("bands")).toObject();
    for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
        bool known = it.key() == QLatin1String("GEN");
        for (const BandDef& band : kTxBands) {
            known = known || it.key() == QLatin1String(band.name);
        }
        if (!known || !it.value().isObject()) {
            continue;
        }
        const QJsonObject in = it.value().toObject();
        const int low = in.value(QStringLiteral("filterLowHz")).toInt(100);
        const int high = in.value(QStringLiteral("filterHighHz")).toInt(3000);
        if (low >= high || low < -12'000 || high > 12'000) {
            continue;
        }
        m_txBandSettings.insert(it.key(), QJsonObject{
            {QStringLiteral("drivePercent"), qBound(0, in.value(QStringLiteral("drivePercent")).toInt(10), 100)},
            {QStringLiteral("tunePercent"), qBound(0, in.value(QStringLiteral("tunePercent")).toInt(10), 100)},
            {QStringLiteral("filterLowHz"), low},
            {QStringLiteral("filterHighHz"), high},
            {QStringLiteral("micGain"), qBound(0, in.value(QStringLiteral("micGain")).toInt(50), 100)},
            {QStringLiteral("monitorEnabled"), in.value(QStringLiteral("monitorEnabled")).toBool(false)},
            {QStringLiteral("monitorLevel"), qBound(0, in.value(QStringLiteral("monitorLevel")).toInt(0), 100)},
            {QStringLiteral("processorEnabled"), in.value(QStringLiteral("processorEnabled")).toBool(false)},
            {QStringLiteral("processorLevel"), qBound(0, in.value(QStringLiteral("processorLevel")).toInt(0), 100)},
        });
    }
}

QJsonObject AnanBackend::captureTxSetpoints() const
{
    QHash<QString, QJsonObject> bands = m_txBandSettings;
    bands.insert(m_txBandKey, QJsonObject{
        {QStringLiteral("drivePercent"), m_txDrivePercent},
        {QStringLiteral("tunePercent"), m_txTunePercent},
        {QStringLiteral("filterLowHz"), m_txFilterLowHz},
        {QStringLiteral("filterHighHz"), m_txFilterHighHz},
        {QStringLiteral("micGain"), m_txMicGain},
        {QStringLiteral("monitorEnabled"), m_txMonitorEnabled},
        {QStringLiteral("monitorLevel"), m_txMonitorLevel},
        {QStringLiteral("processorEnabled"), m_txProcessorEnabled},
        {QStringLiteral("processorLevel"), m_txProcessorLevel},
    });
    QJsonObject serialized;
    for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
        serialized.insert(it.key(), it.value());
    }
    return QJsonObject{{QStringLiteral("bands"), serialized}};
}

void AnanBackend::publishTransmitState()
{
    TransmitDelta transmit;
    transmit.rfPower = m_txDrivePercent;
    transmit.tunePower = m_txTunePercent;
    transmit.mox = m_txSession.state() == TxSessionState::Transmitting
                   && !m_txSession.tuneActive();
    transmit.tune = m_txSession.tuneActive();
    transmit.micSelection = QStringLiteral("PC");
    transmit.micLevel = m_txMicGain;
    transmit.sbMonitor = m_txMonitorEnabled;
    transmit.monGainSb = m_txMonitorLevel;
    transmit.speechProcEnable = m_txProcessorEnabled;
    transmit.speechProcLevel = m_txProcessorLevel;
    transmit.txFilterLow = m_txFilterLowHz;
    transmit.txFilterHigh = m_txFilterHighHz;
    emit transmitChanged(transmit);
}

void AnanBackend::publishTxMeterDefs()
{
    MeterDef forward;
    forward.index = 2;
    forward.source = QStringLiteral("TX");
    forward.name = QStringLiteral("FWDPWR");
    forward.unit = QStringLiteral("Watts");
    forward.low = 0.0;
    forward.high = 120.0;
    forward.description = QStringLiteral(
        "PA forward power from the Alex bridge, Thetis ANAN-7000DLE scaling");
    emit meterDefined(forward);
    MeterDef swr;
    swr.index = 3;
    swr.source = QStringLiteral("TX");
    swr.name = QStringLiteral("SWR");
    swr.unit = QStringLiteral("SWR");
    swr.low = 1.0;
    swr.high = 10.0;
    swr.description = QStringLiteral("Standing wave ratio from the Alex bridge");
    emit meterDefined(swr);
}

void AnanBackend::onTxBandChanged()
{
    const QString key = txBandKeyForHz(txFrequency());
    if (key == m_txBandKey) {
        return;
    }
    captureTxBandState();
    restoreTxBandState(key);
    if (m_txDsp.configured() && !m_txDsp.sessionActive()) {
        configureTxDsp();
    }
    publishTransmitState();
    // The attenuator remembers its own level per band as well.
    m_autoAtt.setBand(txBandKeyForHz(m_frequencyHz));
    if (m_autoAtt.targetLevel() != m_attenuatorDb) {
        applyAttenuatorLevel(m_autoAtt.targetLevel());
    }
    onDiversityBandChanged(txBandKeyForHz(m_frequencyHz));
}

void AnanBackend::rememberDiversityForBand()
{
    if (m_divBandKey.isEmpty()) m_divBandKey = txBandKeyForHz(m_frequencyHz);
    m_divByBand.insert(m_divBandKey, DiversityBandSetting{m_divEnabled, m_divGainDb,
                                                          m_divPhaseDeg, m_divReference});
}

void AnanBackend::onDiversityBandChanged(const QString& key)
{
    if (key == m_divBandKey) return;
    m_divBandKey = key;
    const auto it = m_divByBand.constFind(key);
    if (it == m_divByBand.cend()) {
        // No memory yet: carry the current settings over. The band gets a
        // memory of its own only when the operator changes something on it
        // (the verb calls rememberDiversityForBand), so a mere visit never
        // freezes stale values under a band.
        return;
    }
    const bool changed = it->enabled != m_divEnabled || it->gainDb != m_divGainDb
                         || it->phaseDeg != m_divPhaseDeg || it->reference != m_divReference;
    m_divEnabled = it->enabled;
    m_divGainDb = it->gainDb;
    m_divPhaseDeg = it->phaseDeg;
    m_divReference = it->reference;
    if (changed) {
        applyDiversity();
        publishDiversityStatus(kDiversityStatusRequestId);
    }
}

// ── Seam verbs ──────────────────────────────────────────────────────────────

TxSessionPlan AnanBackend::makeTxSessionPlan() const
{
    TxSessionPlan plan;
    plan.carrierHz = txFrequency();
    plan.tune = m_txTuneActive;
    plan.rawDrive = driveByteForPercent(m_txTuneActive ? m_txTuneHardwarePercent
                                                       : m_txDriveHardwarePercent);
    plan.paEnabled = true;
    return plan;
}

void AnanBackend::setKeying(bool key)
{
    setKeying(key, BackendKeyingSource::UiMox);
}

void AnanBackend::setKeying(bool key, BackendKeyingSource source)
{
    if (!m_connected) {
        return;
    }
    if (key) {
        m_txTuneActive = false;
    }
    if (!m_txSession.requestHardwareCertificationIntent(intentFor(source), key,
                                                        makeTxSessionPlan())) {
        emit connectionError(QString::fromStdString(m_txSession.lastError()));
    }
    publishTransmitState();
}

void AnanBackend::setTune(bool on, int tunePowerPercent)
{
    if (tunePowerPercent >= 0) {
        m_txTunePercent = qBound(0, tunePowerPercent, 100);
        m_txTuneHardwarePercent = m_txTunePercent;
        captureTxBandState();
        emit operatingStateChanged();
    }
    if (!m_connected) {
        return;
    }
    m_txTuneActive = on;
    if (!m_txSession.requestHardwareCertificationIntent(TxIntentSource::Tune, on,
                                                        makeTxSessionPlan())) {
        m_txTuneActive = false;
        emit connectionError(QString::fromStdString(m_txSession.lastError()));
    }
    if (!on) {
        m_txTuneActive = false;
    }
    publishTransmitState();
}

void AnanBackend::setTuneMode(const QString& mode)
{
    m_txTwoTone = mode.compare(QLatin1String("two_tone"), Qt::CaseInsensitive) == 0;
}

double AnanBackend::twoToneSign() const
{
    AnanTxMode mode{};
    if (AnanTxDsp::parseMode(txMode().toStdString(), mode)
        && (mode == AnanTxMode::Lsb || mode == AnanTxMode::Cwl || mode == AnanTxMode::Digl)) {
        return -1.0;
    }
    return 1.0;
}

// ── Transmit spectrum ───────────────────────────────────────────────────────

void AnanBackend::onTxSpectrumTick()
{
    if (m_txSession.state() == TxSessionState::Rx) return;
    std::size_t read = m_txSpecRead.load(std::memory_order_relaxed);
    const std::size_t write = m_txSpecWrite.load(std::memory_order_acquire);
    bool produced = false;
    float peakPower = 0.0F;
    while (read != write) {
        const DucPacket& packet = m_txSpecRing[read % kTxSpecRingSize];
        // The display convention wants the conjugate (Hl2RxDsp does the same
        // for the receiver), so the sidebands land where the receiver draws them.
        m_txSpecScratch.resize(packet.size());
        for (std::size_t i = 0; i < packet.size(); ++i) {
            m_txSpecScratch[i] = std::conj(packet[i]);
            peakPower = std::max(peakPower, std::norm(packet[i]));
        }
        if (m_txSpectrum.process(m_txSpecScratch, m_txSpectrumBins) > 0) produced = true;
        ++read;
    }
    m_txSpecRead.store(read, std::memory_order_release);
    // Peak hold with a ~10 dB/s release, so word gaps do not flicker the
    // low-drive badge and a quiet mic shows within a second.
    m_txPeakEnvelope = std::max(std::sqrt(peakPower), m_txPeakEnvelope * 0.9F);
    if (produced) publishTxSpectrum(m_txSpectrumBins);
}

// SunSdrBackend::publishTxSpectrum, with the 192 kHz DUC in place of the
// 39.0625 kHz wire: the TX bins are parked at their carrier-relative
// frequencies on the receiver's viewport, RX bin spacing preserved, Artemis'
// fixed TX-relative presentation (floor -145, offset -75).
void AnanBackend::publishTxSpectrum(const std::vector<float>& wireBins)
{
    if (wireBins.empty()) return;
    const double rate = static_cast<double>(m_ddcRateHz);
    const double wantedSpan = m_txSlice < 4 ? m_displayBandwidthHz : m_rx2SpanHz;
    const double span = wantedSpan > 0.0 ? wantedSpan : usableSpanHz(m_ddcRateHz);
    const int fftSize = dspConfig().fftSize;
    int displayCount = qRound(fftSize * span / rate);
    displayCount = qBound(2, displayCount, fftSize);
    if ((displayCount & 1) != 0) --displayCount;
    const double center = m_txSlice < 4
        ? (m_viewCenterHz > 0.0 ? m_viewCenterHz : m_panCenterHz) : m_rx2ViewHz;
    const double binWidthHz = span / displayCount;
    constexpr float floorDb = -145.0F;
    constexpr float displayOffsetDb = -75.0F;
    constexpr double kWireRate = static_cast<double>(kDucRateHz);
    const int sourceCount = static_cast<int>(wireBins.size());
    m_txDisplayBins.assign(static_cast<std::size_t>(displayCount), floorDb);
    for (int dst = 0; dst < displayCount; ++dst) {
        const double lowOffsetHz = center - span * 0.5 + dst * binWidthHz - txFrequency();
        const double highOffsetHz = lowOffsetHz + binWidthHz;
        if (highOffsetHz <= -kWireRate * 0.5 || lowOffsetHz >= kWireRate * 0.5) continue;
        const int first = qBound(0, static_cast<int>(std::floor((lowOffsetHz / kWireRate + 0.5) * sourceCount)), sourceCount - 1);
        const int last = qBound(first + 1, static_cast<int>(std::ceil((highOffsetHz / kWireRate + 0.5) * sourceCount)), sourceCount);
        const float peakDbfs = *std::max_element(wireBins.begin() + first, wireBins.begin() + last);
        m_txDisplayBins[static_cast<std::size_t>(dst)] = std::max(floorDb, displayOffsetDb + peakDbfs);
    }
    setProperty("waterfallFrameCenterMhz", center / 1.0e6);
    setProperty("waterfallFrameBandwidthMhz", span / 1.0e6);
    setProperty(qPrintable(QStringLiteral("waterfallFrameCenterMhz.%1").arg(m_txSlice / 4)), center / 1.0e6);
    setProperty(qPrintable(QStringLiteral("waterfallFrameBandwidthMhz.%1").arg(m_txSlice / 4)), span / 1.0e6);
    emit spectrumFrameReady(m_txSlice / 4, floatBytes(m_txDisplayBins));
    emit waterfallRowReady(m_txSlice / 4, floatBytes(m_txDisplayBins));
}

void AnanBackend::setTunePower(int percent)
{
    m_txTunePercent = qBound(0, percent, 100);
    // 1:1 until the model hands over the calibrated value; the verb follows
    // this call on a host-calibrated family.
    m_txTuneHardwarePercent = m_txTunePercent;
    captureTxBandState();
    emit operatingStateChanged();
}

void AnanBackend::setTxPower(int percent)
{
    const int clamped = qBound(0, percent, 100);
    // Same setpoint re-sent (RadioModel hands the calibrated drive over before
    // every key, and CAT clients repeat their key command while keyed): keep
    // the calibrated drive. Resetting it here put the 1:1 byte back on a keyed
    // PA until the calibrated verb arrived.
    if (clamped == m_txDrivePercent && m_txDriveCalibrated) {
        return;
    }
    m_txDrivePercent = clamped;
    m_txDriveHardwarePercent = m_txDrivePercent;
    m_txDriveCalibrated = false;
    captureTxBandState();
    emit operatingStateChanged();
    // No live apply: the uncalibrated 1:1 byte must never reach a keyed PA
    // (87 % -> byte 222 -> ~170 W on the 7000DLE). The model's
    // txHardwareDrivePercent verb follows at once and applies the calibrated
    // byte live; until then a keyed session keeps its previous drive.
}

void AnanBackend::applyLiveDrive()
{
    // Live: the drive byte is one high-priority field, so a slider move
    // while keyed takes effect without re-arming (a TUNE carrier keeps its
    // own setpoint).
    if (m_txSession.state() == TxSessionState::Transmitting && !m_txTuneActive) {
        m_txSession.updateDrive(driveByteForPercent(m_txDriveHardwarePercent));
    }
}

void AnanBackend::setTxFilter(int lowHz, int highHz)
{
    if (lowHz >= highHz || lowHz < -12'000 || highHz > 12'000) {
        return;
    }
    m_txFilterLowHz = lowHz;
    m_txFilterHighHz = highHz;
    captureTxBandState();
    emit operatingStateChanged();
}

void AnanBackend::setMicGain(int level)
{
    m_txMicGain = qBound(0, level, 100);
    m_txDsp.setMicrophoneGain(micLinearGain(m_txMicGain));
    captureTxBandState();
    emit operatingStateChanged();
}

void AnanBackend::setTxMonitor(bool on, int level)
{
    m_txMonitorEnabled = on;
    m_txMonitorLevel = qBound(0, level, 100);
    applyTxMonitor();
    captureTxBandState();
    emit operatingStateChanged();
}

void AnanBackend::applyTxMonitor() noexcept
{
    // Level is a plain volume: 100 is the demodulated signal as-is, 50 is
    // -6 dB. Zero is the same as off; the receiver's frames keep the bus.
    const bool on = m_txMonitorEnabled && m_txMonitorLevel > 0;
    AetherSDR::dsp::TxMonitorTap& tap = m_txDsp.monitor();
    tap.setGain(static_cast<float>(m_txMonitorLevel) / 100.0F);
    tap.setEnabled(on);
    m_txMonitorOn.store(on, std::memory_order_release);
}

void AnanBackend::setSpeechProcessor(bool on, int level)
{
    m_txProcessorEnabled = on;
    m_txProcessorLevel = qBound(0, level, 100);
    m_txDsp.setProcessor(m_txProcessorEnabled, static_cast<double>(m_txProcessorLevel) * 0.2);
    captureTxBandState();
    emit operatingStateChanged();
}

double AnanBackend::micLinearGain(int percent) noexcept
{
    // 50 % is unity; 100 % is +20 dB, 0 % is -20 dB, the SunSDR mapping.
    return std::pow(10.0, (std::clamp(percent, 0, 100) - 50) / 50.0);
}

bool AnanBackend::configureTxDsp()
{
    AnanTxMode mode{};
    if (!AnanTxDsp::parseMode(txMode().toStdString(), mode)) {
        return false;
    }
    AnanTxFilter filter{static_cast<double>(m_txFilterLowHz),
                        static_cast<double>(m_txFilterHighHz)};
    // The slice's mode owns the sideband; the filter edges are stored as
    // audio-positive for LSB as well, so mirror them onto the lower side.
    if (mode == AnanTxMode::Lsb || mode == AnanTxMode::Digl || mode == AnanTxMode::Cwl) {
        filter = {-static_cast<double>(m_txFilterHighHz), -static_cast<double>(m_txFilterLowHz)};
    } else if (mode == AnanTxMode::Am || mode == AnanTxMode::Dsb) {
        filter = {-static_cast<double>(m_txFilterHighHz), static_cast<double>(m_txFilterHighHz)};
    }
    if (!m_txDsp.configure(mode, filter)) {
        return false;
    }
    m_txDsp.setMicrophoneGain(micLinearGain(m_txMicGain));
    m_txDsp.setProcessor(m_txProcessorEnabled, static_cast<double>(m_txProcessorLevel) * 0.2);
    applyTxMonitor();
    return true;
}

void AnanBackend::submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                                bool clientLeveled)
{
    Q_UNUSED(clientLeveled);
    if (!m_txAudioAdmitted.load(std::memory_order_acquire)
        || m_txTuneActive || sampleRateHz != 24'000
        || (int16Stereo.size() % 4) != 0) {
        return;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(int16Stereo.constData());
    std::vector<float> mono;
    mono.reserve(static_cast<std::size_t>(int16Stereo.size() / 4));
    for (qsizetype offset = 0; offset < int16Stereo.size(); offset += 4) {
        const std::uint16_t leftBits = static_cast<std::uint16_t>(bytes[offset])
            | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8);
        const std::uint16_t rightBits = static_cast<std::uint16_t>(bytes[offset + 2])
            | (static_cast<std::uint16_t>(bytes[offset + 3]) << 8);
        const float left = static_cast<std::int16_t>(leftBits) / 32768.0F;
        const float right = static_cast<std::int16_t>(rightBits) / 32768.0F;
        mono.push_back(0.5F * (left + right));
    }
    const QByteArray upsampled = m_txAudioResampler->process(
        mono.data(), static_cast<int>(mono.size()));
    const auto* samples = reinterpret_cast<const float*>(upsampled.constData());
    const qsizetype sampleCount = upsampled.size() / static_cast<qsizetype>(sizeof(float));
    for (qsizetype index = 0; index < sampleCount; ++index) {
        m_txMicBlock[m_txMicFill++] = samples[index];
        if (m_txMicFill == m_txMicBlock.size()) {
            m_txMicFill = 0;
            if (!m_txDsp.processMicrophone(m_txMicBlock)) {
                m_txAudioAdmitted.store(false, std::memory_order_release);
                m_txSession.onAudioLoss();
                publishTransmitState();
                return;
            }
            emit meterUpdate(QStringLiteral("TX:MIC"), m_txDsp.microphonePeakDbfs());
            emit meterUpdate(QStringLiteral("TX:IQPEAK"), m_txDsp.iqPeakDbfs());
        }
    }
}

// ── Transport (control plane) ───────────────────────────────────────────────

bool AnanBackend::isNetworkCapable() const noexcept
{
    return true;
}

bool AnanBackend::submit(const TxStep& step)
{
    if (!m_client || !m_rxThread || !m_rxThread->isRunning()) {
        return false;
    }
    bool ok = false;
    QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), step, &ok]() {
        switch (step.kind) {
        case TxStep::Kind::TxFrequency:
            client->setTxFrequency(static_cast<std::uint64_t>(std::llround(step.hz)));
            break;
        case TxStep::Kind::Drive:
            client->setDrive(step.drive);
            break;
        case TxStep::Kind::PaEnable:
            client->setPaEnabled(step.on);
            break;
        case TxStep::Kind::Ptt:
            client->setPtt(step.on);
            break;
        }
        ok = client->isRunning();
    }, Qt::BlockingQueuedConnection);
    return ok;
}

// ── Runtime (DSP and DUC stream) ────────────────────────────────────────────

// ── PureSignal ──────────────────────────────────────────────────────────────
// The radio streams DDC0 (PA feedback, ADC0 behind the Alex PS relay) with
// DDC1 (the exciter reference, ADC index 2 = the DAC loopback) folded into
// its packets at 192 kHz while keyed; WDSP's calibrator in the TX channel
// solves the predistortion and the channel's iqc applies it. Thetis
// console.cs:8265-8274 (DDC set), pihpsdr new_protocol.c / transmitter.c
// (feed order, control bits, feedback level window 140..165 on info[4]).

DdcAssignment AnanBackend::currentDdcAssignment(bool pureSignal) const
{
    std::array<SliceConfig, 5> slices{};
    slices[0].live = true;
    slices[0].frequencyHz = static_cast<std::int64_t>(m_panCenterHz);
    slices[0].sampleRateHz = m_ddcRateHz;
    slices[1].live = m_extra[4].enabled;
    slices[1].frequencyHz = static_cast<std::int64_t>(m_rx2CenterHz);
    slices[1].sampleRateHz = m_ddcRateHz;
    slices[1].antennaIndex = 1;
    CommandState scratch;
    scratch.pureSignalRun = pureSignal;
    scratch.mox = pureSignal;
    // PureSignal owns the DDC0/DDC1 pair while keyed; diversity has it back
    // on unkey (pihpsdr new_protocol.c:330 "no diversity mixer upon TX").
    scratch.diversity = m_divEnabled && !pureSignal;
    return assignDdcs(scratch, slices);
}

// ── Diversity receive ───────────────────────────────────────────────────────

void AnanBackend::applyDiversity()
{
    // pihpsdr radio_calc_div_params: amplitude 10^(dB/20), angle in radians.
    const double amplitude = std::pow(10.0, 0.05 * m_divGainDb);
    const double arg = m_divPhaseDeg * std::numbers::pi / 180.0;
    m_divCos.store(static_cast<float>(amplitude * std::cos(arg)), std::memory_order_relaxed);
    m_divSin.store(static_cast<float>(amplitude * std::sin(arg)), std::memory_order_relaxed);
    m_divRef.store(m_divReference, std::memory_order_relaxed);
    if (!m_client) return;
    const bool on = m_divEnabled;
    // While PureSignal holds the pair the assignment waits for the disarm,
    // which recomputes it with diversity in.
    const bool pairBusy = m_psArmed;
    const DdcAssignment assignment = currentDdcAssignment(pairBusy);
    QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), on, pairBusy, assignment]() {
        client->setDiversityActive(on);
        if (!pairBusy) client->setDdcAssignment(assignment);
    }, Qt::QueuedConnection);
}

void AnanBackend::publishDiversityStatus(quint64 requestId)
{
    emit extensionResult(requestId, QVariantMap{
        {QStringLiteral("enabled"), m_divEnabled},
        {QStringLiteral("gainDb"), m_divGainDb},
        {QStringLiteral("phaseDeg"), m_divPhaseDeg},
        {QStringLiteral("reference"), m_divReference}});
}

void AnanBackend::applyPureSignalToChannel()
{
    WdspChannel* ch = m_txDsp.wdsp();
    if (!ch) return;
    ch->pureSignalConfigure(kPsFeedbackRateHz, kPsHardwarePeak);
    ch->pureSignalSetRunCalibration(m_psEnabled);
    if (m_psEnabled) {
        // Auto: continuous recalibration (pihpsdr tx_ps_resume automode);
        // otherwise the operator triggers single calibrations.
        ch->pureSignalControl(false, false, m_psAutoCal, false);
    } else {
        ch->pureSignalControl(true, false, false, false);
    }
}

void AnanBackend::pureSignalArm()
{
    if (m_psArmed) return;
    m_psArmed = true;
    applyPureSignalToChannel();
    const int att = m_psAttByBand.value(txBandKeyForHz(txFrequency()), m_psFeedbackAttDb);
    m_psFeedbackAttDb = att;
    const DdcAssignment assignment = currentDdcAssignment(true);
    if (m_client) {
        QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), att, assignment]() {
            client->setPureSignalFeedbackAtt(att);
            client->setPureSignalActive(true);
            client->setDdcAssignment(assignment);
        }, Qt::QueuedConnection);
    }
}

void AnanBackend::pureSignalDisarm()
{
    if (!m_psArmed) return;
    m_psArmed = false;
    if (WdspChannel* ch = m_txDsp.wdsp()) {
        ch->pureSignalSetMox(false);
    }
    const DdcAssignment assignment = currentDdcAssignment(false);
    if (m_client) {
        QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), assignment]() {
            client->setPureSignalActive(false);
            client->setDdcAssignment(assignment);
        }, Qt::QueuedConnection);
    }
}

void AnanBackend::feedPureSignal(const float* reference, const float* feedback, int pairs)
{
    if (!m_psArmed || pairs <= 0) return;
    WdspChannel* ch = m_txDsp.wdsp();
    if (!ch) return;
    const std::size_t n = static_cast<std::size_t>(pairs) * 2;
    m_psRef.resize(n);
    m_psFb.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        m_psRef[i] = static_cast<double>(reference[i]);
        m_psFb[i] = static_cast<double>(feedback[i]);
    }
    ch->pureSignalFeed(m_psRef.data(), m_psFb.data(), pairs);
}

void AnanBackend::onPureSignalTick()
{
    if (!m_psEnabled) return;
    WdspChannel* ch = m_txDsp.wdsp();
    if (ch) {
        const WdspChannel::PureSignalInfo info = ch->pureSignalInfo();
        m_psInfo = info.info;
        m_psMaxTx = info.maxTx;
    }
    // Feedback level control, pihpsdr ps_menu.c: keep info[4] inside
    // 140..165 by stepping the feedback ADC's attenuation; one step per
    // second, mostly right in one go (20 log10 of the ratio to 152).
    const bool keyed = m_psArmed && m_txSession.state() == TxSessionState::Transmitting;
    const int level = m_psInfo[4];
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (keyed && m_psAutoAtt && level > 0 && now - m_psLastAttStepMs >= 1000) {
        int att = m_psFeedbackAttDb;
        if (level > 165) {
            att += std::max(1, qRound(20.0 * std::log10(level / 152.0)));
        } else if (level < 140) {
            att -= std::max(1, qRound(20.0 * std::log10(152.0 / level)));
        }
        att = qBound(0, att, 31);
        if (att != m_psFeedbackAttDb) {
            m_psFeedbackAttDb = att;
            m_psAttByBand.insert(txBandKeyForHz(txFrequency()), att);
            m_psLastAttStepMs = now;
            if (m_client) {
                QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), att]() {
                    client->setPureSignalFeedbackAtt(att);
                }, Qt::QueuedConnection);
            }
            qCInfo(lcAnan) << "PureSignal: feedback level" << level << "-> attenuation" << att << "dB";
            emit operatingStateChanged();
        }
    }
    publishPureSignalStatus(kPureSignalStatusRequestId);
}

void AnanBackend::publishPureSignalStatus(quint64 requestId)
{
    const bool keyed = m_psArmed && m_txSession.state() == TxSessionState::Transmitting;
    emit extensionResult(requestId, QVariantMap{
        {QStringLiteral("enabled"), m_psEnabled},
        {QStringLiteral("autoCal"), m_psAutoCal},
        {QStringLiteral("autoAtt"), m_psAutoAtt},
        {QStringLiteral("feedbackAttDb"), m_psFeedbackAttDb},
        {QStringLiteral("feedbackLevel"), m_psInfo[4]},
        {QStringLiteral("correcting"), m_psInfo[14] != 0},
        {QStringLiteral("state"), m_psInfo[15]},
        {QStringLiteral("maxTx"), m_psMaxTx},
        {QStringLiteral("keyed"), keyed},
        {QStringLiteral("txPeak"), static_cast<double>(m_txPeakEnvelope)},
        {QStringLiteral("lowDrive"), keyed && m_txPeakEnvelope < kPsLowDrivePeak},
        {QStringLiteral("hardwarePeak"), kPsHardwarePeak},
        {QStringLiteral("band"), txBandKeyForHz(txFrequency())}});
}

bool AnanBackend::prepareAndFlush()
{
    if (m_txPacerThread.joinable()) {
        m_txPacerThread.request_stop();
        m_txPacerThread.join();
    }
    m_txAudioAdmitted.store(false, std::memory_order_release);
    m_txCarrierOn.store(false, std::memory_order_release);
    m_txDsp.endSession();
    resetTxAudioQueue();
    // A two-tone TUNE is modulation: it runs the TX DSP like MOX, with the
    // output generator in place of the microphone. A plain TUNE is the DC
    // carrier and needs no DSP.
    m_txTwoToneSession = m_txTuneActive && m_txTwoTone;
    const bool usesDsp = !m_txTuneActive || m_txTwoToneSession;
    if (!m_txTuneActive && !m_txDriveCalibrated) {
        // The model hands the calibrated percent over before every MOX key;
        // a raw 1:1 percent here is a wiring fault, and the operator should
        // see it in the log next to the keyed line (100 % = drive byte 255).
        qCWarning(lcAnan) << "MOX keyed with the uncalibrated 1:1 drive percent"
                          << m_txDrivePercent << "-> byte" << driveByteForPercent(m_txDriveHardwarePercent);
    }
    if (usesDsp && (!configureTxDsp() || !m_txDsp.beginSession())) {
        return false;
    }
    if (m_txTwoToneSession) {
        if (WdspChannel* ch = m_txDsp.wdsp()) {
            // The generator sits after the modulator, so its tones carry no
            // sideband of their own: +f radiates above the carrier whatever
            // the mode. Mirror them below it on the lower-sideband modes, as
            // pihpsdr's tx_set_twotone does, so 2TONE lands where LSB speech
            // would (live 2026-09-14: the pair sat above the dial on 40 m LSB).
            const double sign = twoToneSign();
            ch->setTxTwoToneGenerator(true, sign * kTwoToneF1Hz, sign * kTwoToneF2Hz, kTwoToneMagnitude);
        }
    }
    // PureSignal wants modulation to fit against: MOX or the two-tone TUNE
    // (Thetis' PS-A + 2TON). A bare carrier gives the calibrator nothing.
    if (m_psEnabled && usesDsp) {
        pureSignalArm();
    }
    m_txSpectrum.reset();
    m_txPeakEnvelope = 0.0F;
    m_txSpecWrite.store(0, std::memory_order_relaxed);
    m_txSpecRead.store(0, std::memory_order_relaxed);
    // The raw sender for the pacer thread: the client's own socket, so the
    // radio sees the DUC stream from the same source port as the control
    // plane. Fetched on the client's thread, used only from the pacer's.
    AnanClient::NativeDucSender sender;
    QMetaObject::invokeMethod(m_client.get(), [client = m_client.get(), &sender]() {
        sender = client->nativeDucSender();
    }, Qt::BlockingQueuedConnection);
    if (!sender.valid()) {
        return false;
    }
    m_ducSender = sender;
    return true;
}

bool AnanBackend::beginZeroIqReadiness()
{
    // Silence on 1029 before the key: the pacer starts here, with nothing
    // admitted, and the DUC FIFO fills with zeros while PTT goes down.
    m_txMuteRx.store(true, std::memory_order_release);
    QMetaObject::invokeMethod(m_client.get(), [this] {
        for (int id = 1; id < kSliceCount; ++id) { m_extra[id].audio.clear(); }
    }, Qt::BlockingQueuedConnection);
    startTxPacerThread();
    if (m_txSpectrumTimer) m_txSpectrumTimer->start();
    return m_txPacerThread.joinable();
}

bool AnanBackend::admitModulatedIq()
{
    if (m_txTuneActive && !m_txTwoToneSession) {
        m_txCarrierOn.store(true, std::memory_order_release);
    } else {
        m_txAudioAdmitted.store(true, std::memory_order_release);
        if (m_psArmed) {
            if (WdspChannel* ch = m_txDsp.wdsp()) ch->pureSignalSetMox(true);
        }
    }
    return true;
}

void AnanBackend::muteToZeroIq() noexcept
{
    m_txAudioAdmitted.store(false, std::memory_order_release);
    m_txCarrierOn.store(false, std::memory_order_release);
    if (m_psArmed) {
        if (WdspChannel* ch = m_txDsp.wdsp()) ch->pureSignalSetMox(false);
    }
}

bool AnanBackend::stopDrainAndFlush() noexcept
{
    pureSignalDisarm();
    if (m_txSpectrumTimer) m_txSpectrumTimer->stop();
    if (m_txTwoToneSession) {
        if (WdspChannel* ch = m_txDsp.wdsp()) ch->setTxTwoToneGenerator(false, kTwoToneF1Hz, kTwoToneF2Hz, kTwoToneMagnitude);
        m_txTwoToneSession = false;
    }
    m_txAudioAdmitted.store(false, std::memory_order_release);
    m_txCarrierOn.store(false, std::memory_order_release);
    if (m_txPacerThread.joinable()) {
        m_txPacerThread.request_stop();
        m_txPacerThread.join();
    }
    m_txDsp.endSession();
    resetTxAudioQueue();
    QMetaObject::invokeMethod(m_client.get(), [this] {
        for (int id = 1; id < kSliceCount; ++id) { m_extra[id].audio.clear(); }
    }, Qt::BlockingQueuedConnection);
    m_rxSettleUntilNs.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            (std::chrono::steady_clock::now() + kRxSettleAfterUnkey).time_since_epoch()).count(),
        std::memory_order_release);
    m_txMuteRx.store(false, std::memory_order_release);
    return true;
}

bool AnanBackend::rxAudioSilenced() const noexcept
{
    if (m_txMuteRx.load(std::memory_order_acquire)) return true;
    const std::int64_t until = m_rxSettleUntilNs.load(std::memory_order_acquire);
    return until != 0
        && std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count() < until;
}

// ── DUC stream ──────────────────────────────────────────────────────────────

void AnanBackend::resetTxAudioQueue() noexcept
{
    m_txAudioRead.store(0, std::memory_order_relaxed);
    m_txAudioWrite.store(0, std::memory_order_relaxed);
    m_txMicFill = 0;
    if (m_txAudioResampler) {
        m_txAudioResampler->reset();
    }
}

bool AnanBackend::enqueueTxAudioPacket(const DucPacket& packet) noexcept
{
    const std::size_t write = m_txAudioWrite.load(std::memory_order_relaxed);
    const std::size_t next = (write + 1) % kTxAudioQueueCapacity;
    if (next == m_txAudioRead.load(std::memory_order_acquire)) {
        return false;
    }
    m_txAudioQueue[write] = packet;
    m_txAudioWrite.store(next, std::memory_order_release);
    return true;
}

bool AnanBackend::dequeueTxAudioPacket(DucPacket& packet) noexcept
{
    const std::size_t read = m_txAudioRead.load(std::memory_order_relaxed);
    if (read == m_txAudioWrite.load(std::memory_order_acquire)) {
        return false;
    }
    packet = m_txAudioQueue[read];
    m_txAudioRead.store((read + 1) % kTxAudioQueueCapacity, std::memory_order_release);
    return true;
}

void AnanBackend::startTxPacerThread()
{
    const AnanClient::NativeDucSender sender = m_ducSender;
    m_txPacerThread = std::jthread([this, sender](std::stop_token stop) {
        DucPacket packet{};
        DucPacket carrier{};
        // A carrier is DC on the DUC: constant I, zero Q, just under full
        // scale so the int24 encoder never clips.
        carrier.fill(std::complex<float>{0.99F, 0.0F});
#ifdef Q_OS_WIN
        const bool timerResolutionRaised = ::timeBeginPeriod(1) == TIMERR_NOERROR;
        constexpr DWORD kHighResolutionTimer = 0x00000002;
        HANDLE timer = ::CreateWaitableTimerExW(
            nullptr, nullptr,
            CREATE_WAITABLE_TIMER_MANUAL_RESET | kHighResolutionTimer,
            TIMER_ALL_ACCESS);
        if (timer == nullptr) {
            timer = ::CreateWaitableTimerExW(
                nullptr, nullptr, CREATE_WAITABLE_TIMER_MANUAL_RESET, TIMER_ALL_ACCESS);
        }
        DWORD taskIndex = 0;
        HANDLE mmcss = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        if (mmcss != nullptr) {
            ::AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_HIGH);
        } else {
            ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        }
        LARGE_INTEGER frequency{};
        LARGE_INTEGER counter{};
        ::QueryPerformanceFrequency(&frequency);
        ::QueryPerformanceCounter(&counter);
        // 1.25 ms per packet; wake 250 us early and hold the exact deadline.
        const LONGLONG ticksPerPacket = frequency.QuadPart * kDucSamplesPerPacket / kDucRateHz;
        const LONGLONG spinMargin = frequency.QuadPart / 4000;
        LONGLONG nextTarget = counter.QuadPart + ticksPerPacket;
#else
        auto nextTarget = std::chrono::steady_clock::now()
            + std::chrono::duration_cast<std::chrono::steady_clock::duration>(kDucPacketPeriod);
#endif
        std::uint32_t sequence = 0;
        std::uint64_t underruns = 0;
        while (!stop.stop_requested()) {
#ifdef Q_OS_WIN
            ::QueryPerformanceCounter(&counter);
            const LONGLONG remaining = nextTarget - counter.QuadPart;
            const LONGLONG timerTicks = remaining - spinMargin;
            if (timer != nullptr && timerTicks > 0) {
                LARGE_INTEGER due{};
                due.QuadPart = -(timerTicks * 10'000'000 / frequency.QuadPart);
                if (::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                    ::WaitForSingleObject(timer, INFINITE);
                }
            }
            do {
                ::QueryPerformanceCounter(&counter);
                if (counter.QuadPart >= nextTarget) {
                    break;
                }
                YieldProcessor();
            } while (!stop.stop_requested());
#else
            std::this_thread::sleep_until(nextTarget - std::chrono::microseconds(1500));
            while (!stop.stop_requested() && std::chrono::steady_clock::now() < nextTarget) {
                std::this_thread::yield();
            }
#endif
            if (stop.stop_requested()) {
                break;
            }
            if (m_txCarrierOn.load(std::memory_order_acquire)) {
                packet = carrier;
            } else if (m_txAudioAdmitted.load(std::memory_order_acquire)) {
                bool have = dequeueTxAudioPacket(packet);
                if (!have && m_txTwoToneSession) {
                    // No microphone during a two-tone TUNE: push silence
                    // through the DSP so the output generator makes packets.
                    // 64 samples at 48 kHz become 256 at 192 kHz, about one
                    // packet per call; submitTxAudio is idle while tuning, so
                    // this is the only producer.
                    static const std::array<float, AnanTxDsp::kInputSamples> silence{};
                    for (int i = 0; i < 4 && !have; ++i) {
                        if (!m_txDsp.processMicrophone(silence)) break;
                        have = dequeueTxAudioPacket(packet);
                    }
                }
                if (!have) {
                    // Silence is safer than replaying speech when capture stalls.
                    packet.fill({});
                    ++underruns;
                    m_txPath.silencePadded.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                packet.fill({});
            }
            {
                // Transmit spectrum tap: single producer, drop when the ring
                // is full rather than touch the pacing.
                const std::size_t w = m_txSpecWrite.load(std::memory_order_relaxed);
                if (w - m_txSpecRead.load(std::memory_order_acquire) < kTxSpecRingSize) {
                    m_txSpecRing[w % kTxSpecRingSize] = packet;
                    m_txSpecWrite.store(w + 1, std::memory_order_release);
                }
            }
            const DucDatagram datagram = encodeDucPacket(sequence++, packet);
            if (!sender.send(datagram.data(), datagram.size())) {
                m_txPath.sendFailures.fetch_add(1, std::memory_order_relaxed);
                QMetaObject::invokeMethod(this, [this]() {
                    m_txSession.onUnderrun();
                    publishTransmitState();
                }, Qt::QueuedConnection);
                break;
            }
            m_txPath.packets.fetch_add(1, std::memory_order_relaxed);
#ifdef Q_OS_WIN
            ::QueryPerformanceCounter(&counter);
            // How far past its deadline this packet actually left.
            m_txPath.noteLateUs(static_cast<int>(std::max<LONGLONG>(0,
                (counter.QuadPart - nextTarget) * 1'000'000 / frequency.QuadPart)));
            {
                const TxDeadlineAdvance advance =
                    advanceDucDeadline(nextTarget, counter.QuadPart, ticksPerPacket);
                if (advance.resynchronized)
                    m_txPath.lateResyncs.fetch_add(1, std::memory_order_relaxed);
                nextTarget = advance.nextTarget;
            }
#else
            m_txPath.noteLateUs(static_cast<int>(std::max<long long>(0,
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - nextTarget).count())));
            nextTarget += std::chrono::duration_cast<std::chrono::steady_clock::duration>(kDucPacketPeriod);
#endif
        }
        m_txPacketsSent.store(sequence, std::memory_order_relaxed);
        m_txPacerUnderruns.store(underruns, std::memory_order_relaxed);
#ifdef Q_OS_WIN
        if (mmcss != nullptr) {
            ::AvRevertMmThreadCharacteristics(mmcss);
        }
        if (timer != nullptr) {
            ::CloseHandle(timer);
        }
        if (timerResolutionRaised) {
            ::timeEndPeriod(1);
        }
#endif
    });
}

// ── Telemetry ───────────────────────────────────────────────────────────────

void AnanBackend::learnIdleDetectorAdc(const HighPriorityStatus& status)
{
    // Only a settled receive state with the hardware PTT line clear is a
    // zero reading; Preparing / Armed / Stopping can carry the PA's tail.
    if (m_txSession.state() != TxSessionState::Rx || status.ptt) {
        return;
    }
    const double fwd = status.forwardPower;
    const double rev = status.reversePower;
    if (fwd > kIdleAdcCeiling || rev > kIdleAdcCeiling) {
        return;
    }
    if (!m_txIdleAdcSeeded) {
        m_txIdleAdcSeeded = true;
        m_txFwdAdcZero = fwd;
        m_txRevAdcZero = rev;
        qCInfo(lcAnan).noquote()
            << QStringLiteral("detector zero from the unkeyed radio: fwdAdc=%1 revAdc=%2 "
                              "(Thetis 7000DLE reference %3 / %4)")
                   .arg(fwd, 0, 'f', 0).arg(rev, 0, 'f', 0)
                   .arg(kAdcCalOffset).arg(kRevAdcCalOffset);
        return;
    }
    m_txFwdAdcZero += kIdleAdcAlpha * (fwd - m_txFwdAdcZero);
    m_txRevAdcZero += kIdleAdcAlpha * (rev - m_txRevAdcZero);
}

void AnanBackend::handleTxTelemetry(const HighPriorityStatus& status)
{
    if (m_txSession.state() != TxSessionState::Transmitting) {
        learnIdleDetectorAdc(status);
        return;
    }
    if (m_txMeterClock.isValid() && m_txMeterClock.elapsed() < 100) {
        return;
    }
    m_txMeterClock.restart();
    const double forward = bridgeWatts(status.forwardPower, kBridgeVolt, m_txFwdAdcZero);
    const double reverse = bridgeWatts(status.reversePower,
                                       txBandKeyForHz(txFrequency()) == QLatin1String("6m")
                                           ? kRevBridgeVolt6m : kRevBridgeVolt,
                                       m_txRevAdcZero);
    emit meterUpdate(QStringLiteral("TX:FWDADC"), status.forwardPower);
    emit meterUpdate(QStringLiteral("TX:REVADC"), status.reversePower);
    emit meterUpdate(QStringLiteral("TX:FWDPWR"), forward);
    double swr = 0.0;
    if (forward > 0.05 && reverse >= 0.0 && reverse < forward) {
        const double rho = std::sqrt(reverse / forward);
        swr = std::min(9.99, (1.0 + rho) / (1.0 - rho));
        emit meterUpdate(QStringLiteral("TX:SWR"), swr);
    }
    if (!m_txTelemetryLogClock.isValid() || m_txTelemetryLogClock.elapsed() >= 1000) {
        m_txTelemetryLogClock.restart();
        qCInfo(lcAnan).noquote()
            << QStringLiteral("power telemetry: fwdAdc=%1 revAdc=%2 zero=%3/%4 fwdW=%5 "
                              "revW=%6 swr=%7 exciter=%8 txHz=%9 drive=%10 ducPackets=%11")
                   .arg(status.forwardPower).arg(status.reversePower)
                   .arg(m_txFwdAdcZero, 0, 'f', 0).arg(m_txRevAdcZero, 0, 'f', 0)
                   .arg(forward, 0, 'f', 1).arg(reverse, 0, 'f', 2)
                   .arg(swr, 0, 'f', 2)
                   .arg(status.exciterPower).arg(txFrequency(), 0, 'f', 0)
                   .arg(m_txTuneActive ? m_txTunePercent : m_txDrivePercent)
                   .arg(m_txPacketsSent.load(std::memory_order_relaxed));
    }
}

TxSessionState AnanBackend::txSessionState() const noexcept
{
    return m_txSession.state();
}

} // namespace AetherSDR::anan
