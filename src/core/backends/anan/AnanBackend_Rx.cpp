// Multi-receiver composition over the existing Protocol 2 allocator and WDSP.
// Wire authority: AnanProtocol::assignDdcs (Thetis/Nereus provenance there).
#include "AnanBackend.h"
#include "core/backends/MeterDef.h"
#include "core/backends/RadioDelta.h"
#include "core/backends/SliceDelta.h"
#include <QJsonArray>
#include <QThread>
#include <algorithm>
#include <cmath>

namespace AetherSDR::anan {

bool AnanBackend::validSlice(int id) const
{
    return id >= 0 && id < kSliceCount && (id == 0 || m_extra[id].enabled);
}
double AnanBackend::sliceFrequency(int id) const
{
    return id == 0 ? m_frequencyHz : m_extra[id].frequency;
}
QString AnanBackend::sliceMode(int id) const
{
    return id == 0 ? m_mode : m_extra[id].mode;
}

void AnanBackend::initializeExtraReceivers()
{
    for (int id = 0; id < kSliceCount; ++id) {
        m_mixGain[id].store(1.0f);
        m_mixPan[id].store(50);
        if (id == 0) { continue; }
        connect(&m_extra[id].dsp, &hl2::Hl2RxDsp::audioReady, this,
            [this, id](const std::vector<float>& pcm) {
                if (!m_extra[id].running.load(std::memory_order_acquire)) { return; }
                if (m_txMuteRx.load(std::memory_order_acquire)) {
                    m_extra[id].audio.clear();
                    return;
                }
                emit sliceAudioFrameReady(id, floatBytes(pcm));
                auto& queue = m_extra[id].audio;
                queue.insert(queue.end(), pcm.begin(), pcm.end());
                constexpr std::size_t maxSamples = 4800; // 100 ms, 24 kHz stereo
                while (queue.size() > maxSamples) { queue.pop_front(); }
            }, Qt::DirectConnection);
        connect(&m_extra[id].dsp, &hl2::Hl2RxDsp::meterUpdate, this,
            [this, id](float dbfs) {
                auto& slice = m_extra[id];
                if (!slice.enabled || !m_connected || m_txMuteRx.load()) { return; }
                if (slice.meterClock.isValid() && slice.meterClock.elapsed() < 100) { return; }
                slice.meterClock.start();
                const double trim = m_meterTrimByKey.value(
                    txBandKeyForHz(slice.frequency) + QLatin1Char('|') + m_rxAntenna,
                    m_meterTrimDefaultDb);
                emit meterUpdate(QStringLiteral("SLC%1:LEVEL").arg(id), dbfs + kMeterCalibrationDb + m_attenuatorDb + trim);
            });
    }
    connect(&m_extra[4].dsp, &hl2::Hl2RxDsp::spectrumReady, this,
        [this](const std::vector<float>& bins) { handleRx2Spectrum(bins); }, Qt::DirectConnection);
}

bool AnanBackend::configureExtraReceiver(int id)
{
    auto& slice = m_extra[id];
    // No RX callback can still be inside this channel after the barrier.
    stopExtraReceiver(id);
    hl2::Hl2RxDsp::Config config = dspConfig();
    config.mode = dspMode(slice.mode);
    config.filterLowHz = slice.low;
    config.filterHighHz = slice.high;
    config.agcMode = wdspAgcMode(slice.agc);
    config.spectrumEnabled = id == 4;
    std::string error;
    if (!slice.dsp.configure(config, &error)) {
        emit configurationWarning(QStringLiteral("ANAN slice %1 DSP: %2")
            .arg(id).arg(QString::fromStdString(error)));
        return false;
    }
    slice.dsp.setShift(slice.frequency - (id < 4 ? m_panCenterHz : m_rx2CenterHz));
    slice.dsp.setAgcThreshold(slice.threshold);
    slice.dsp.setNoiseStagesAfterAgc(m_noiseStagesAfterAgc);
    slice.dsp.setNoiseReductionModel(m_nnrModel);
    slice.dsp.setAutoNotch(slice.anf);
    slice.dsp.setNoiseReduction(slice.nr, slice.nrLevel);
    slice.dsp.setNoiseBlanker(slice.nb, slice.nbLevel);
    slice.dsp.setSquelchReferenceDb(kMeterCalibrationDb + m_attenuatorDb + m_meterTrimByKey.value(
        txBandKeyForHz(slice.frequency) + QLatin1Char('|') + m_rxAntenna, m_meterTrimDefaultDb));
    slice.dsp.setSquelch(slice.sql, slice.sqlLevel);
    slice.dsp.setSpectrumRateFps(m_rx2Fps);
    m_mixGain[id].store(slice.muted ? 0.0f : slice.gain);
    m_mixPan[id].store(slice.pan);
    slice.enabled = true;
    slice.running.store(true, std::memory_order_release);
    return true;
}

void AnanBackend::stopExtraReceiver(int id)
{
    m_extra[id].running.store(false, std::memory_order_release);
    QMetaObject::invokeMethod(m_client.get(), [this, id] {
        m_extra[id].audio.clear();
    }, Qt::BlockingQueuedConnection);
}

void AnanBackend::processRxWindow(int window, const std::vector<std::complex<float>>& block)
{
    // Run subsidiary demodulators before the primary audio clock. Queues absorb
    // the small packet phase difference between independent DDC2/DDC3 streams.
    const int first = window == 0 ? 1 : 4;
    for (int id = first; id < (window + 1) * 4; ++id) {
        if (m_extra[id].running.load(std::memory_order_acquire)) {
            m_extra[id].dsp.processIqBlock(block);
        }
    }
    if (window == 0) { m_dsp.processIqBlock(block); }
}

void AnanBackend::mixExtraAudio(std::vector<float>& mixed)
{
    const bool tx = m_txMuteRx.load(std::memory_order_acquire);
    for (int id = 1; id < kSliceCount; ++id) {
        if (!m_extra[id].running.load(std::memory_order_acquire)) { continue; }
        auto& queue = m_extra[id].audio;
        if (tx) { queue.clear(); continue; }
        const float gain = m_mixGain[id].load();
        const int pan = m_mixPan[id].load();
        const float left = gain * (pan <= 50 ? 1.0f : (100 - pan) / 50.0f);
        const float right = gain * (pan >= 50 ? 1.0f : pan / 50.0f);
        const std::size_t count = std::min(mixed.size(), queue.size()) & ~std::size_t{1};
        for (std::size_t i = 0; i < count; ++i) {
            mixed[i] += queue.front() * (i % 2 == 0 ? left : right);
            queue.pop_front();
        }
    }
    for (float& value : mixed) { value = std::clamp(value, -1.0f, 1.0f); }
}

void AnanBackend::publishSliceAvailability()
{
    int available = 3;
    for (int id = 1; id < 4; ++id) { available -= m_extra[id].enabled ? 1 : 0; }
    if (m_extra[4].enabled) {
        available += 3;
        for (int id = 5; id < 8; ++id) { available -= m_extra[id].enabled ? 1 : 0; }
    }
    RadioDelta radio;
    radio.slicesAvailable = available;
    emit radioChanged(radio);
}

void AnanBackend::publishExtraSlice(int id)
{
    const auto& state = m_extra[id];
    if (!state.enabled) { return; }
    MeterDef meter;
    meter.index = 20 + id;
    meter.source = QStringLiteral("SLC");
    meter.sourceIndex = id;
    meter.name = QStringLiteral("LEVEL");
    meter.unit = QStringLiteral("dBm");
    meter.low = -140.0; meter.high = 0.0;
    emit meterDefined(meter);
    SliceDelta slice;
    slice.panId = QString::fromLatin1(id < 4 ? kPanId : kRx2PanId);
    slice.letter = QString(QChar('A' + id));
    slice.frequency = state.frequency / 1.0e6;
    slice.mode = state.mode; slice.modeList = receiveModeNames();
    slice.filterLow = state.low; slice.filterHigh = state.high;
    slice.agcMode = state.agc; slice.agcThreshold = state.threshold;
    if (state.agc != QLatin1String("off")) {
        slice.agcThresholdGuideDbm = state.dsp.agcThresholdReadbackDb();
        slice.agcHangGuideDbm = state.dsp.agcHangReadbackDb();
    }
    slice.step = m_tuningStepHz;
    slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
    slice.rxAntennaList = QStringList{"ANT1", "ANT2", "ANT3", "EXT1", "EXT2", "XVTR"};
    slice.rxAntenna = m_rxAntenna;
    slice.txAntennaList = QStringList{"ANT1", "ANT2", "ANT3"};
    slice.txAntenna = m_txAntenna;
    slice.audioMute = state.muted; slice.audioGain = state.gain * 100.0;
    slice.audioPan = state.pan;
    slice.anf = state.dsp.autoNotchActive();
    slice.squelchOn = state.dsp.squelchActive(); slice.squelchLevel = state.sqlLevel;
    slice.nr = state.dsp.noiseReductionActive(); slice.nrLevel = state.nrLevel;
    slice.nb = state.nb; slice.nbLevel = state.nbLevel;
    slice.active = id == m_activeSlice; slice.txSlice = id == m_txSlice;
    slice.inUse = true;
    emit sliceChanged(id, slice);
}

void AnanBackend::publishRx2Geometry(bool initial)
{
    m_rtRx2Center.store(m_rx2CenterHz);
    m_rtRx2View.store(m_rx2ViewHz);
    m_rtRx2Span.store(m_rx2SpanHz > 0.0 ? m_rx2SpanHz : usableSpanHz(m_ddcRateHz));
    m_rtRx2Trim.store(m_meterTrimByKey.value(
        txBandKeyForHz(m_extra[4].frequency) + QLatin1Char('|') + m_rxAntenna, m_meterTrimDefaultDb));
    if (!m_extra[4].enabled || !m_connected) { return; }
    const QString pan = QString::fromLatin1(kRx2PanId);
    emit panCenterBandwidthChanged(pan, m_rx2ViewHz / 1.e6, m_rtRx2Span.load() / 1.e6);
    emit panBandwidthLimitsChanged(pan, kMinDisplayBandwidthHz / 1.e6, usableSpanHz(m_ddcRateHz) / 1.e6);
    if (initial) { emit panRangeChanged(pan, m_rx2MinDbm, m_rx2MaxDbm); }
    emit panRfGainInfoChanged(pan, 0, 0, 0, QString());
    emit panAntennaListChanged(pan, QStringList{"ANT1", "ANT2", "ANT3", "EXT1", "EXT2", "XVTR"});
    emit panRxAntennaChanged(pan, m_rxAntenna);
    emit panPreampInfoChanged(pan, QStringList{"OFF", "ON"});
    emit panPreampChanged(pan, m_preampOn ? 1 : 0);
    QStringList labels;
    for (int db = 0; db <= 31; ++db) { labels << QStringLiteral("-%1 dB").arg(db); }
    emit panAttenuatorInfoChanged(pan, labels);
    emit panAttenuatorChanged(pan, m_attenuatorDb);
}

void AnanBackend::syncReceiverAssignment()
{
    const DdcAssignment assignment = currentDdcAssignment(m_psArmed);
    const bool second = m_extra[4].enabled;
    const double center = m_rx2CenterHz;
    onClient([assignment, second, center](AnanClient& client) {
        client.setDdcAssignment(assignment);
        client.setDdcFrequency(3, static_cast<std::uint64_t>(center));
        client.setSecondReceiverActive(second);
    });
}

bool AnanBackend::createSlice(const QString& panId, double hz)
{
    if (!m_connected || m_txSession.state() != TxSessionState::Rx || !std::isfinite(hz)
        || hz < 0.0 || hz > 61'440'000.0) { return false; }
    const int window = panId == QLatin1String(kPanId) ? 0
        : panId == QLatin1String(kRx2PanId) && m_extra[4].enabled ? 1 : -1;
    if (window < 0) { return false; }
    const double center = window == 0 ? m_panCenterHz : m_rx2CenterHz;
    if (std::abs(hz - center) > usableSpanHz(m_ddcRateHz) * 0.5 - 12'000.0) { return false; }
    for (int id = window * 4 + 1; id < window * 4 + 4; ++id) {
        auto& state = m_extra[id];
        if (state.enabled) { continue; }
        state.frequency = hz;
        state.mode = sliceMode(window * 4);
        const auto passband = defaultPassbandForMode(state.mode);
        state.low = passband.first; state.high = passband.second;
        if (!configureExtraReceiver(id)) { return false; }
        publishExtraSlice(id);
        publishSliceAvailability();
        emit operatingStateChanged();
        return true;
    }
    return false;
}

bool AnanBackend::createPanadapter()
{
    if (!m_connected || m_extra[4].enabled || m_txSession.state() != TxSessionState::Rx) { return false; }
    auto& state = m_extra[4];
    state.frequency = m_frequencyHz;
    state.mode = m_mode; state.low = m_filterLow; state.high = m_filterHigh;
    m_rx2CenterHz = m_rx2ViewHz = state.frequency;
    m_rx2SpanHz = m_displayBandwidthHz;
    if (!configureExtraReceiver(4)) { return false; }
    syncReceiverAssignment();
    publishRx2Geometry(true);
    publishExtraSlice(4);
    publishSliceAvailability();
    emit operatingStateChanged();
    return true;
}

bool AnanBackend::removeSlice(int id)
{
    if (!m_connected || !validSlice(id) || id == 0 || m_txSession.state() != TxSessionState::Rx) { return false; }
    if (id == 4) { return removePanadapter(QString::fromLatin1(kRx2PanId)); }
    if (m_txSlice == id) { setTxSlice(0); }
    if (m_activeSlice == id) { setActiveSlice(id < 4 ? 0 : 4); }
    stopExtraReceiver(id);
    m_extra[id].enabled = false;
    emit meterRemoved(20 + id);
    emit sliceRemoved(id);
    publishSliceAvailability();
    emit operatingStateChanged();
    return true;
}

bool AnanBackend::removePanadapter(const QString& panId)
{
    if (!m_connected || panId != QLatin1String(kRx2PanId) || !m_extra[4].enabled
        || m_txSession.state() != TxSessionState::Rx) { return false; }
    if (m_txSlice >= 4) { setTxSlice(0); }
    if (m_activeSlice >= 4) { setActiveSlice(0); }
    for (int id = 7; id >= 4; --id) {
        if (!m_extra[id].enabled) { continue; }
        stopExtraReceiver(id);
        m_extra[id].enabled = false;
        emit meterRemoved(20 + id);
        emit sliceRemoved(id);
    }
    syncReceiverAssignment();
    emit panRemoved(QString::fromLatin1(kRx2PanId));
    publishSliceAvailability();
    emit operatingStateChanged();
    return true;
}

void AnanBackend::setActiveSlice(int id)
{
    if (!validSlice(id) || m_activeSlice == id) { return; }
    const int old = m_activeSlice;
    m_activeSlice = id;
    SliceDelta off, on; off.active = false; on.active = true;
    emit sliceChanged(old, off); emit sliceChanged(id, on);
    emit operatingStateChanged();
}

void AnanBackend::updateTxSelection()
{
    const double hz = txFrequency();
    onClient([hz](AnanClient& client) { client.setTxFrequency(static_cast<std::uint64_t>(hz)); });
    onTxBandChanged();
}

void AnanBackend::setTxSlice(int id)
{
    if (!validSlice(id) || m_txSlice == id) { return; }
    if (m_txSession.state() != TxSessionState::Rx) {
        SliceDelta refused; refused.txSlice = false;
        emit sliceChanged(id, refused);
        SliceDelta actual; actual.txSlice = true;
        emit sliceChanged(m_txSlice, actual);
        return;
    }
    const int old = m_txSlice;
    m_txSlice = id;
    updateTxSelection();
    SliceDelta off, on; off.txSlice = false; on.txSlice = true;
    emit sliceChanged(old, off); emit sliceChanged(id, on);
    emit operatingStateChanged();
}

void AnanBackend::refreshReceiverShifts(int window)
{
    const double center = window == 0 ? m_panCenterHz : m_rx2CenterHz;
    for (int id = window * 4; id < (window + 1) * 4; ++id) {
        // The notch reference follows the DDC centre on every DSP in the
        // window, enabled or not, so a slice opened later starts in step.
        receiverDsp(id).setNotchTuneFrequency(center);
        if (!validSlice(id)) { continue; }
        receiverDsp(id).setShift(sliceFrequency(id) - center);
    }
}

// ── Manual notch filters ────────────────────────────────────────────────────
//
// The SunSDR backend's implementation over the same Hl2RxDsp. One record
// list; its index IS the WDSP notch index on every receiver, which is why an
// edit goes to all eight DSPs whether or not their slice is open: Hl2RxDsp
// mirrors a notch it is told about before it has a channel and replays the
// mirror on configure(), so a receiver opened later carries the same set at
// the same indexes.

void AnanBackend::syncNotchTuneFrequencies()
{
    for (int id = 0; id < kSliceCount; ++id) {
        receiverDsp(id).setNotchTuneFrequency(id < 4 ? m_panCenterHz : m_rx2CenterHz);
    }
}

void AnanBackend::seedNotchesIntoDsps()
{
    syncNotchTuneFrequencies();
    for (int id = 0; id < kSliceCount; ++id) {
        hl2::Hl2RxDsp& dsp = receiverDsp(id);
        dsp.clearNotches();   // REPLACE, never append: idempotent wherever it is called
        for (std::size_t index = 0; index < m_notches.size(); ++index) {
            const NotchRecord& notch = m_notches[index];
            dsp.addNotch(static_cast<int>(index), notch.centerHz, notch.widthHz, notch.active);
        }
        dsp.setNotchesEnabled(m_notchesEnabled);
    }
}

QJsonArray AnanBackend::notchesJson() const
{
    QJsonArray saved;
    for (const NotchRecord& notch : m_notches) {
        saved.append(QJsonObject{{QStringLiteral("centerHz"), notch.centerHz},
                                 {QStringLiteral("widthHz"), notch.widthHz},
                                 {QStringLiteral("active"), notch.active}});
    }
    return saved;
}

void AnanBackend::restoreNotches(const QJsonArray& saved)
{
    // The store replaces the set, as it does for every other remembered
    // value; an empty state is a radio with no notches. Fresh ids: the GUI
    // learns them from publishInitialState() after the connect.
    m_notches.clear();
    const int ceiling = capabilities().maxNotchFilters;
    for (const QJsonValue& value : saved) {
        if (!value.isObject() || static_cast<int>(m_notches.size()) >= ceiling) { break; }
        const QJsonObject notch = value.toObject();
        const double centerHz = notch.value(QStringLiteral("centerHz")).toDouble(0.0);
        const double widthHz = notch.value(QStringLiteral("widthHz")).toDouble(0.0);
        if (!std::isfinite(centerHz) || centerHz <= 0.0 || centerHz > 61'440'000.0
            || !std::isfinite(widthHz) || widthHz <= 0.0) { continue; }
        m_notches.push_back(NotchRecord{m_nextNotchId++, centerHz,
                                        std::clamp(widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0),
                                        notch.value(QStringLiteral("active")).toBool(true)});
    }
    seedNotchesIntoDsps();
}

int AnanBackend::notchIndexFor(int notchId) const
{
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        if (m_notches[index].id == notchId) { return static_cast<int>(index); }
    }
    return -1;
}

int AnanBackend::appliedNotchCount(int sliceId) const noexcept
{
    if (sliceId < 0 || sliceId >= kSliceCount) { return 0; }
    return receiverDsp(sliceId).wdspNotchCount();
}

void AnanBackend::createNotch(double centerHz, double widthHz)
{
    if (!m_connected || centerHz <= 0.0 || !std::isfinite(centerHz) || !std::isfinite(widthHz)
        || static_cast<int>(m_notches.size()) >= capabilities().maxNotchFilters) {
        return;
    }
    const double width = std::clamp(widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0);
    const int index = static_cast<int>(m_notches.size());
    const NotchRecord notch{m_nextNotchId++, centerHz, width, true};
    m_notches.push_back(notch);
    syncNotchTuneFrequencies();
    for (int id = 0; id < kSliceCount; ++id) {
        receiverDsp(id).addNotch(index, centerHz, width, true);
    }
    NotchDelta applied;
    applied.centerHz = centerHz;
    applied.widthHz = width;
    applied.active = true;
    emit notchChanged(notch.id, applied);
    emit operatingStateChanged();   // the store follows the set
}

void AnanBackend::setNotch(int notchId, const NotchDelta& delta)
{
    const int index = notchIndexFor(notchId);
    if (index < 0) { return; }
    NotchRecord& notch = m_notches[static_cast<std::size_t>(index)];
    if (delta.centerHz && std::isfinite(*delta.centerHz)) { notch.centerHz = *delta.centerHz; }
    if (delta.widthHz && std::isfinite(*delta.widthHz)) {
        notch.widthHz = std::clamp(*delta.widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0);
    }
    if (delta.active) { notch.active = *delta.active; }
    for (int id = 0; id < kSliceCount; ++id) {
        receiverDsp(id).editNotch(index, notch.centerHz, notch.widthHz, notch.active);
    }
    NotchDelta applied;
    applied.centerHz = notch.centerHz;
    applied.widthHz = notch.widthHz;
    applied.active = notch.active;
    emit notchChanged(notch.id, applied);
    emit operatingStateChanged();   // the store follows the set
}

void AnanBackend::removeNotch(int notchId)
{
    const int index = notchIndexFor(notchId);
    if (index < 0) { return; }
    m_notches.erase(m_notches.begin() + index);
    for (int id = 0; id < kSliceCount; ++id) {
        receiverDsp(id).removeNotch(index);
    }
    emit notchRemoved(notchId);
    emit operatingStateChanged();
}

void AnanBackend::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    for (int id = 0; id < kSliceCount; ++id) {
        receiverDsp(id).setNotchesEnabled(on);
    }
}

bool AnanBackend::tuneReceiverSlice(int id, double hz)
{
    if (!m_connected || !validSlice(id)) { return false; }
    if (!std::isfinite(hz) || hz < 0.0 || hz > 61'440'000.0
        || m_txSession.state() != TxSessionState::Rx) {
        SliceDelta actual; actual.frequency = sliceFrequency(id) / 1.e6;
        emit sliceChanged(id, actual);
        return false;
    }
    const int window = id / 4;
    const double half = usableSpanHz(m_ddcRateHz) * 0.5 - 12'000.0;
    double lowest = hz, highest = hz;
    int peers = 0;
    for (int other = window * 4; other < (window + 1) * 4; ++other) {
        if (other == id || !validSlice(other)) { continue; }
        ++peers;
        lowest = std::min(lowest, sliceFrequency(other));
        highest = std::max(highest, sliceFrequency(other));
    }
    if (highest - lowest > 2.0 * half) {
        emit configurationWarning(QStringLiteral("ANAN: these slices cannot fit in one receiver window. Use the other receiver or close an outlying slice."));
        SliceDelta actual; actual.frequency = sliceFrequency(id) / 1.e6;
        emit sliceChanged(id, actual);
        return false;
    }
    double& center = window == 0 ? m_panCenterHz : m_rx2CenterHz;
    const double previousCenter = center;
    center = peers == 0 && std::abs(hz - center) > half
        ? hz : std::clamp(center, highest - half, lowest + half);
    if (id == 0) { m_frequencyHz = hz; }
    else { m_extra[id].frequency = hz; }
    if (window == 0) {
        if (center != previousCenter) { m_viewCenterHz = 0.0; }
        publishRealtimeGeometry(); publishPanGeometry();
    } else {
        if (center != previousCenter) { m_rx2ViewHz = center; }
        publishRx2Geometry();
    }
    refreshReceiverShifts(window);
    const double tunedCenter = center;
    onClient([window, tunedCenter](AnanClient& client) {
        client.setDdcFrequency(kDdc + window, static_cast<std::uint64_t>(tunedCenter));
    });
    if (id == m_txSlice) { updateTxSelection(); }
    SliceDelta delta; delta.frequency = hz / 1.e6;
    if (id == 0) {
        refreshMeterTrim();
        m_autoAtt.setBand(txBandKeyForHz(m_frequencyHz));
        if (m_autoAtt.targetLevel() != m_attenuatorDb) { applyAttenuatorLevel(m_autoAtt.targetLevel()); }
        onDiversityBandChanged(txBandKeyForHz(m_frequencyHz));
        // The new band's own squelch memory, reported so the SQL controls
        // follow the slice rather than showing the previous band's state.
        applySquelchBand();
        delta.squelchOn = m_dsp.squelchActive();
        delta.squelchLevel = m_squelchLevel;
        // Likewise the band's own audio level, so the AF slider follows.
        if (applyAudioBand()) { delta.audioGain = static_cast<double>(qRound(100.0 * m_audioGain)); }
    } else {
        refreshSquelchReferences();  // the extra slice's trim key moved with it
    }
    emit sliceChanged(id, delta);
    emit operatingStateChanged();
    return true;
}

void AnanBackend::setExtraOption(int id, const QString& option, const QVariant& value)
{
    if (!validSlice(id) || id == 0) { return; }
    auto& state = m_extra[id];
    if (option == "mode") {
        const QString mode = value.toString().trimmed().toUpper();
        if (!receiveModeNames().contains(mode) || (id == m_txSlice && m_txSession.state() != TxSessionState::Rx)) { return; }
        state.mode = mode;
        const auto passband = defaultPassbandForMode(mode);
        state.low = passband.first; state.high = passband.second;
        state.dsp.setMode(dspMode(mode)); state.dsp.setFilter(state.low, state.high);
        if (id == m_txSlice) { updateTxSelection(); }
    } else if (option == "filter") {
        const QVariantList limits = value.toList();
        if (limits.size() != 2 || limits[0].toInt() >= limits[1].toInt()) { return; }
        state.low = limits[0].toInt(); state.high = limits[1].toInt();
        state.dsp.setFilter(state.low, state.high);
    } else if (option == "agc") {
        const QVariantList values = value.toList();
        state.agc = values[0].toString().toLower();
        state.threshold = qBound(-140, values[1].toInt(), -20);
        state.dsp.setAgc(wdspAgcMode(state.agc), 120.0);
        state.dsp.setAgcThreshold(state.threshold);
    } else if (option == "anf") {
        if (state.dsp.setAutoNotch(value.toBool())) { state.anf = value.toBool(); }
    } else if (option == "sql") {
        const QVariantList values = value.toList();
        if (values.size() != 2) { return; }
        const bool on = values[0].toBool(); const int level = qBound(0, values[1].toInt(), 100);
        if (state.dsp.setSquelch(on, level)) { state.sql = on; state.sqlLevel = level; }
    } else if (option == "nr" || option == "nb") {
        const QVariantList values = value.toList();
        const bool on = values[0].toBool(); const int level = qBound(0, values[1].toInt(), 100);
        if (option == "nr") {
            if (state.dsp.setNoiseReduction(on, level)) { state.nr = on; state.nrLevel = level; }
        } else {
            state.nb = on; state.nbLevel = level; state.dsp.setNoiseBlanker(on, level);
        }
    } else if (option == "mute") { state.muted = value.toBool(); }
    else if (option == "gain") { state.gain = qBound(0, value.toInt(), 100) / 100.0f; }
    else if (option == "pan") { state.pan = qBound(0, value.toInt(), 100); }
    else { return; }
    m_mixGain[id].store(state.muted ? 0.0f : state.gain);
    m_mixPan[id].store(state.pan);
    publishExtraSlice(id);
    emit operatingStateChanged();
}

QJsonObject AnanBackend::captureExtraReceivers() const
{
    QJsonArray slices;
    for (int id = 1; id < kSliceCount; ++id) {
        const auto& state = m_extra[id];
        slices.append(QJsonObject{{"id", id}, {"enabled", state.enabled},
            {"frequencyHz", state.frequency}, {"mode", state.mode},
            {"low", state.low}, {"high", state.high}, {"agc", state.agc},
            {"threshold", state.threshold}, {"anf", state.anf}, {"nr", state.nr},
            {"nrLevel", state.nrLevel}, {"nb", state.nb}, {"nbLevel", state.nbLevel},
            {"sql", state.sql}, {"sqlLevel", state.sqlLevel},
            {"muted", state.muted}, {"gain", state.gain}, {"pan", state.pan}});
    }
    return {{"version", 1}, {"slices", slices}, {"active", m_activeSlice}, {"txSlice", m_txSlice},
        {"primaryCenterHz", m_panCenterHz}, {"rx2CenterHz", m_rx2CenterHz},
        {"rx2ViewHz", m_rx2ViewHz}, {"rx2SpanHz", m_rx2SpanHz},
        {"rx2MinDbm", m_rx2MinDbm}, {"rx2MaxDbm", m_rx2MaxDbm}, {"rx2Fps", m_rx2Fps}};
}

void AnanBackend::restoreExtraReceivers(const QJsonObject& config)
{
    const auto frequency = [](double hz, double fallback) {
        return std::isfinite(hz) && hz >= 0.0 && hz <= 61'440'000.0 ? hz : fallback;
    };
    for (int id = 1; id < kSliceCount; ++id) {
        stopExtraReceiver(id);
        auto& state = m_extra[id];
        state.enabled = false; state.frequency = m_frequencyHz; state.mode = m_mode;
        state.low = m_filterLow; state.high = m_filterHigh;
        state.agc = m_agcMode; state.threshold = m_agcThresholdDbm;
        state.anf = state.nr = state.nb = state.muted = false;
        state.nrLevel = state.nbLevel = state.pan = 50; state.gain = 1.0f;
        state.sql = false; state.sqlLevel = 20;
    }
    m_activeSlice = m_txSlice = 0;
    m_rx2CenterHz = m_rx2ViewHz = m_frequencyHz; m_rx2SpanHz = 0.0;
    m_rx2MinDbm = -150.0; m_rx2MaxDbm = -30.0; m_rx2Fps = 25;
    if (config.value("version").toInt() != 1) { return; }
    m_panCenterHz = frequency(config.value("primaryCenterHz").toDouble(m_frequencyHz), m_frequencyHz);
    m_rx2CenterHz = frequency(config.value("rx2CenterHz").toDouble(m_frequencyHz), m_frequencyHz);
    m_rx2ViewHz = frequency(config.value("rx2ViewHz").toDouble(m_rx2CenterHz), m_rx2CenterHz);
    m_rx2SpanHz = qBound(kMinDisplayBandwidthHz, config.value("rx2SpanHz").toDouble(usableSpanHz(m_ddcRateHz)), usableSpanHz(m_ddcRateHz));
    m_rx2MinDbm = qBound(-250.0, config.value("rx2MinDbm").toDouble(-150.0), 0.0);
    m_rx2MaxDbm = qBound(m_rx2MinDbm + 10.0, config.value("rx2MaxDbm").toDouble(-30.0), 50.0);
    m_rx2Fps = qBound(1, config.value("rx2Fps").toInt(25), 76);
    for (const QJsonValue& item : config.value("slices").toArray()) {
        const QJsonObject json = item.toObject();
        const int id = json.value("id").toInt(-1);
        if (id < 1 || id >= kSliceCount) { continue; }
        auto& state = m_extra[id];
        state.enabled = json.value("enabled").toBool();
        state.frequency = frequency(json.value("frequencyHz").toDouble(m_frequencyHz), m_frequencyHz);
        const QString mode = json.value("mode").toString();
        if (receiveModeNames().contains(mode)) { state.mode = mode; }
        state.low = qBound(-20000, json.value("low").toInt(-2900), 20000);
        state.high = qBound(-20000, json.value("high").toInt(-100), 20000);
        if (state.low >= state.high) { std::tie(state.low, state.high) = defaultPassbandForMode(state.mode); }
        state.agc = json.value("agc").toString("med");
        state.threshold = qBound(-140, json.value("threshold").toInt(-95), -20);
        state.anf = json.value("anf").toBool(); state.nr = json.value("nr").toBool(); state.nb = json.value("nb").toBool();
        state.nrLevel = qBound(0, json.value("nrLevel").toInt(50), 100);
        state.nbLevel = qBound(0, json.value("nbLevel").toInt(50), 100);
        state.sql = json.value("sql").toBool();
        state.sqlLevel = qBound(0, json.value("sqlLevel").toInt(20), 100);
        state.muted = json.value("muted").toBool(); state.gain = qBound(0.0, json.value("gain").toDouble(1.0), 1.0);
        state.pan = qBound(0, json.value("pan").toInt(50), 100);
    }
    // A low-bandwidth reconnect may no longer contain the saved subsidiaries.
    // Never silently demodulate an aliased frequency outside the captured span.
    const double half = usableSpanHz(m_ddcRateHz) * 0.5 - 12'000.0;
    if (std::abs(m_frequencyHz - m_panCenterHz) > half) { m_panCenterHz = m_frequencyHz; }
    if (std::abs(m_extra[4].frequency - m_rx2CenterHz) > half) {
        m_rx2CenterHz = m_rx2ViewHz = m_extra[4].frequency;
    }
    for (int id = 1; id < kSliceCount; ++id) {
        if ((id >= 5 && !m_extra[4].enabled)
            || std::abs(m_extra[id].frequency - (id < 4 ? m_panCenterHz : m_rx2CenterHz)) > half) {
            m_extra[id].enabled = false;
        }
    }
    const double viewOffset = (usableSpanHz(m_ddcRateHz) - m_rx2SpanHz) * 0.5;
    m_rx2ViewHz = std::clamp(m_rx2ViewHz, m_rx2CenterHz - viewOffset, m_rx2CenterHz + viewOffset);
    const int active = config.value("active").toInt();
    const int tx = config.value("txSlice").toInt();
    if (validSlice(active)) { m_activeSlice = active; }
    if (validSlice(tx)) { m_txSlice = tx; }
}

void AnanBackend::handleRx2Spectrum(const std::vector<float>& binsDbfs)
{
    // While keyed the pan shows the transmitted signal (onTxSpectrumTick),
    // not the receiver behind the thrown relay.
    if (m_txMuteRx.load(std::memory_order_acquire)) return;
    const int nativeCount = static_cast<int>(binsDbfs.size());
    if (nativeCount < 4) return;
    const double rate = static_cast<double>(m_rtRateHz.load(std::memory_order_acquire));
    const double panCenter = m_rtRx2Center.load(std::memory_order_acquire);
    const double viewCenterStored = m_rtRx2View.load(std::memory_order_acquire);
    const double viewCenter = viewCenterStored > 0.0 ? viewCenterStored : panCenter;
    const double span = m_rtRx2Span.load(std::memory_order_acquire);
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
                                                  m_rtRx2Trim.load());
    m_spectrumScratch.resize(static_cast<std::size_t>(displayCount));
    for (int i = 0; i < displayCount; ++i) {
        m_spectrumScratch[static_cast<std::size_t>(i)] =
            static_cast<float>(binsDbfs[static_cast<std::size_t>(first + i)] + offset);
    }
    emit spectrumFrameReady(1, floatBytes(m_spectrumScratch));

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
        setProperty("waterfallFrameCenterMhz.1", frameCenterMhz);
        setProperty("waterfallFrameBandwidthMhz.1", frameBandwidthMhz);
    }, Qt::QueuedConnection);
    emit waterfallRowReady(1, floatBytes(m_waterfallScratch));
}


} // namespace AetherSDR::anan
