#include "RadeStats.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr double kFloorDbfs = -150.0;

double toDbfs(double linear)
{
    return linear > 0.0 ? std::max(kFloorDbfs, 20.0 * std::log10(linear)) : kFloorDbfs;
}

} // namespace

void RadeStatsAccumulator::reset(qint64 nowMs)
{
    *this = RadeStatsAccumulator{};
    m_lastSnapshotMs = nowMs;
}

void RadeStatsAccumulator::onRxFrame(const RxFrame& f)
{
    ++m_totalFrames;
    m_samplesConsumed += f.nin;

    if (!m_synced && f.syncedAfter) {
        // A new over: restart the per-over figures and the timing record, so
        // the clock estimate describes the station now being received.
        ++m_acquisitions;
        m_overValid = true;
        m_overFrames = 0;
        m_overSeconds = 0.0;
        m_overSnrMin = 0.0f;
        m_overSnrMax = 0.0f;
        m_overUwBits = 0;
        m_overUwErrors = 0;
        m_overSnrSum = 0.0;
        m_overSnrCount = 0;
        m_overFrameIndex = 0;
        m_timing.clear();
    }

    if (f.syncedAfter) {
        ++m_syncedFrames;
        ++m_overFrames;
        m_overSeconds = static_cast<double>(m_overFrames) * kFrameSeconds;
        m_snrDb = f.snrDb;
        m_freqOffsetHz = f.freqOffsetHz;

        // Only frames demodulated in steady tracking carry a refined timing
        // estimate. The receiver has already prepared the next intake: when
        // it slips by one symbol it moves tmax the other way, so add the slip
        // back to locate the frame just demodulated in the absolute stream.
        if (f.syncedBefore && f.bufSamples > 0) {
            const qint64 position = m_samplesConsumed - f.bufSamples + f.tmax
                                    + (f.ninNext - kFrameSamples);
            m_timing.push_back({m_overFrameIndex, position});
            while (static_cast<int>(m_timing.size()) > kClockWindowFrames)
                m_timing.pop_front();
        }
        ++m_overFrameIndex;

        if (m_overFrames > static_cast<quint64>(kSnrSettleFrames)) {
            if (m_overSnrCount == 0) {
                m_overSnrMin = m_overSnrMax = f.snrDb;
            } else {
                m_overSnrMin = std::min(m_overSnrMin, f.snrDb);
                m_overSnrMax = std::max(m_overSnrMax, f.snrDb);
            }
            m_overSnrSum += f.snrDb;
            ++m_overSnrCount;
        }
        if (!f.endOfOver)
            ++m_framesDecoded;
    }

    if (f.uwBits > 0) {
        m_uwBits += static_cast<quint64>(f.uwBits);
        m_uwErrors += static_cast<quint64>(f.uwErrors);
        m_uwBitsWindow += static_cast<quint64>(f.uwBits);
        m_uwErrorsWindow += static_cast<quint64>(f.uwErrors);
        m_overUwBits += static_cast<quint64>(f.uwBits);
        m_overUwErrors += static_cast<quint64>(f.uwErrors);
    }

    if (m_synced && !f.syncedAfter) {
        if (f.endOfOver) {
            ++m_endOfOvers;
        } else {
            ++m_syncLosses;
            if (f.uwFail)
                ++m_syncLossesUw;
            else
                ++m_syncLossesFade;
        }
    }
    m_synced = f.syncedAfter;

    m_decodeSumUs += f.decodeUs;
    m_decodeMaxUs = std::max(m_decodeMaxUs, f.decodeUs);
    m_decodeSessionMaxUs = std::max(m_decodeSessionMaxUs, f.decodeUs);
    ++m_decodeCount;
}

void RadeStatsAccumulator::onRxInput(const float* samples, int count)
{
    if (!samples || count <= 0)
        return;
    m_rxSeen = true;
    for (int i = 0; i < count; ++i) {
        const float a = std::fabs(samples[i]);
        if (a > m_rxPeak)
            m_rxPeak = a;
        if (a >= 0.999f) {
            ++m_rxClipsWindow;
            ++m_rxClipsTotal;
        }
    }
}

void RadeStatsAccumulator::onTxFrame(const float* modem, int count, qint64 encodeUs)
{
    ++m_txFrames;
    ++m_txFramesWindow;
    m_encodeSumUs += encodeUs;
    m_encodeMaxUs = std::max(m_encodeMaxUs, encodeUs);
    if (!modem || count <= 0)
        return;
    for (int i = 0; i < count; ++i) {
        const float a = std::fabs(modem[i]);
        m_txSumSq += static_cast<double>(modem[i]) * modem[i];
        if (a > m_txPeak)
            m_txPeak = a;
        if (a >= 1.0f)
            ++m_txClipsTotal;
    }
    m_txSamples += static_cast<quint64>(count);
}

void RadeStatsAccumulator::onEooSent()
{
    ++m_eooSent;
}

void RadeStatsAccumulator::onCallsign(qint64 nowMs, const QString& callsign)
{
    const QString cs = callsign.trimmed().toUpper();
    if (cs.isEmpty())
        return;
    // The callsign rides the end-of-over frame, where the receiver's SNR
    // average is at its lowest: it has been drifting down through the closing
    // frames. List the whole over's mean instead, past the settling second.
    RadeHeardStation h{cs, nowMs, m_snrDb, m_snrDb, m_snrDb, m_freqOffsetHz};
    if (m_overSnrCount > 0) {
        h.snrDb = static_cast<float>(m_overSnrSum / m_overSnrCount);
        h.snrMinDb = m_overSnrMin;
        h.snrMaxDb = m_overSnrMax;
    }
    m_heard.prepend(h);
    while (m_heard.size() > kHeardMax)
        m_heard.removeLast();
}

bool RadeStatsAccumulator::clockOffset(double* ppm, double* spanSeconds) const
{
    const int n = static_cast<int>(m_timing.size());
    if (n < kClockMinFrames)
        return false;
    // Least-squares slope of frame position against frame number, relative
    // to the first point so the sums stay small.
    const TimingPoint& first = m_timing.front();
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    for (const TimingPoint& p : m_timing) {
        const double x = static_cast<double>(p.frame - first.frame);
        const double y = static_cast<double>(p.position - first.position);
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    const double denom = n * sxx - sx * sx;
    if (denom <= 0.0)
        return false;
    const double slope = (n * sxy - sx * sy) / denom;   // samples per frame
    if (ppm)
        *ppm = (slope - kFrameSamples) / kFrameSamples * 1.0e6;
    if (spanSeconds)
        *spanSeconds = static_cast<double>(m_timing.back().frame - first.frame) * kFrameSeconds;
    return true;
}

RadeStatsSnapshot RadeStatsAccumulator::snapshot(qint64 nowMs)
{
    RadeStatsSnapshot s;
    s.active = true;
    s.timestampMs = nowMs;

    s.synced = m_synced;
    s.snrDb = m_snrDb;
    s.freqOffsetHz = m_freqOffsetHz;
    s.syncedForSeconds = m_synced ? m_overSeconds : 0.0;

    s.clockOffsetValid = clockOffset(&s.clockOffsetPpm, &s.clockSpanSeconds);

    s.overValid = m_overValid && m_overSnrCount > 0;
    s.overActive = m_synced;
    s.overSeconds = m_overSeconds;
    if (m_overSnrCount > 0) {
        s.overSnrMin = m_overSnrMin;
        s.overSnrMax = m_overSnrMax;
        s.overSnrMean = m_overSnrSum / m_overSnrCount;
    }
    s.overUwBits = m_overUwBits;
    s.overUwErrors = m_overUwErrors;

    s.sessionSeconds = static_cast<double>(m_totalFrames) * kFrameSeconds;
    s.syncedSeconds = static_cast<double>(m_syncedFrames) * kFrameSeconds;
    s.acquisitions = m_acquisitions;
    s.syncLosses = m_syncLosses;
    s.syncLossesUw = m_syncLossesUw;
    s.syncLossesFade = m_syncLossesFade;
    s.uwBits = m_uwBits;
    s.uwErrors = m_uwErrors;
    s.uwBitsWindow = m_uwBitsWindow;
    s.uwErrorsWindow = m_uwErrorsWindow;
    m_uwBitsWindow = 0;
    m_uwErrorsWindow = 0;
    s.endOfOvers = m_endOfOvers;
    s.framesDecoded = m_framesDecoded;

    if (m_decodeCount > 0) {
        s.decodeMeanMs = m_decodeSumUs / 1000.0 / m_decodeCount;
        s.decodeMaxMs = m_decodeMaxUs / 1000.0;
    }
    s.decodeSessionMaxMs = m_decodeSessionMaxUs / 1000.0;
    m_decodeSumUs = 0;
    m_decodeMaxUs = 0;
    m_decodeCount = 0;

    s.rxInputValid = m_rxSeen;
    s.rxPeakDbfs = toDbfs(m_rxPeak);
    s.rxClipsWindow = m_rxClipsWindow;
    s.rxClipsTotal = m_rxClipsTotal;
    m_rxSeen = false;
    m_rxPeak = 0.0f;
    m_rxClipsWindow = 0;

    s.txActive = m_txFramesWindow > 0;
    if (s.txActive) {
        m_lastTxRmsDbfs = m_txSamples > 0
            ? toDbfs(std::sqrt(m_txSumSq / static_cast<double>(m_txSamples)))
            : kFloorDbfs;
        m_lastTxPeakDbfs = toDbfs(m_txPeak);
        m_lastEncodeMeanMs = m_encodeSumUs / 1000.0 / static_cast<double>(m_txFramesWindow);
        m_lastEncodeMaxMs = m_encodeMaxUs / 1000.0;
    }
    s.txFrames = m_txFrames;
    s.eooSent = m_eooSent;
    s.txRmsDbfs = m_lastTxRmsDbfs;
    s.txPeakDbfs = m_lastTxPeakDbfs;
    s.txClipsTotal = m_txClipsTotal;
    s.encodeMeanMs = m_lastEncodeMeanMs;
    s.encodeMaxMs = m_lastEncodeMaxMs;
    m_txFramesWindow = 0;
    m_txSumSq = 0.0;
    m_txSamples = 0;
    m_txPeak = 0.0f;
    m_encodeSumUs = 0;
    m_encodeMaxUs = 0;

    s.heard = m_heard;
    m_lastSnapshotMs = nowMs;
    return s;
}

} // namespace AetherSDR
