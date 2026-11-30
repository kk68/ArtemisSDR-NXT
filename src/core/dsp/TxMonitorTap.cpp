// =================================================================
// src/core/dsp/TxMonitorTap.cpp  (AetherSunSDR)
// =================================================================
//
// See TxMonitorTap.h for the design and provenance.
//
// Modification history (AetherSunSDR):
//   2026-09-23 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code.
// =================================================================

#include "core/dsp/TxMonitorTap.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace AetherSDR::dsp {

namespace {

std::array<float, TxMonitorTap::kTaps> makeCoefficients() noexcept
{
    // Hamming-windowed sinc, normalised to unity DC gain — the same recipe
    // as ArtemisSDR-Next's SunSdrAudioDecimator, retuned for 8:1.
    std::array<float, TxMonitorTap::kTaps> h{};
    constexpr int order = static_cast<int>(TxMonitorTap::kTaps) - 1;
    const double cutoffNorm = TxMonitorTap::kCutoffHz / TxMonitorTap::kInputRateHz;
    double sum = 0.0;
    for (int n = 0; n <= order; ++n) {
        const int k = n - order / 2;
        const double sinc = k == 0
            ? 2.0 * cutoffNorm
            : std::sin(2.0 * std::numbers::pi * cutoffNorm * k) / (std::numbers::pi * k);
        const double window = 0.54 - 0.46 * std::cos(2.0 * std::numbers::pi * n / order);
        const double tap = sinc * window;
        h[static_cast<std::size_t>(n)] = static_cast<float>(tap);
        sum += tap;
    }
    for (float& tap : h) {
        tap = static_cast<float>(tap / sum);
    }
    return h;
}

const std::array<float, TxMonitorTap::kTaps>& coefficientTable() noexcept
{
    static const std::array<float, TxMonitorTap::kTaps> table = makeCoefficients();
    return table;
}

constexpr float kDcBlockPole = static_cast<float>(
    1.0 - 2.0 * std::numbers::pi * TxMonitorTap::kDcBlockHz / TxMonitorTap::kOutputRateHz);

} // namespace

TxMonitorTap::TxMonitorTap()
{
    setFmDeviationHz(kDefaultFmDeviationHz);
    (void)coefficientTable();
}

void TxMonitorTap::setHandler(Handler handler)
{
    m_handler = std::move(handler);
}

void TxMonitorTap::setEnabled(bool on) noexcept
{
    const bool was = m_enabled.exchange(on, std::memory_order_acq_rel);
    if (on && !was) {
        m_resetPending.store(true, std::memory_order_release);
    }
}

bool TxMonitorTap::enabled() const noexcept
{
    return m_enabled.load(std::memory_order_acquire);
}

void TxMonitorTap::setGain(float linear) noexcept
{
    if (!std::isfinite(linear) || linear < 0.0F) {
        linear = 0.0F;
    }
    m_gain.store(linear, std::memory_order_release);
}

float TxMonitorTap::gain() const noexcept
{
    return m_gain.load(std::memory_order_acquire);
}

void TxMonitorTap::setDemod(Demod demod) noexcept
{
    m_demod.store(static_cast<int>(demod), std::memory_order_release);
}

TxMonitorTap::Demod TxMonitorTap::demod() const noexcept
{
    return static_cast<Demod>(m_demod.load(std::memory_order_acquire));
}

void TxMonitorTap::setFmDeviationHz(double deviationHz) noexcept
{
    // Full deviation is a per-sample phase step of 2π·dev/fs; scale that
    // to ±1.0 so the monitor level matches the other modes.
    const double dev = std::isfinite(deviationHz) && deviationHz > 0.0
        ? deviationHz : kDefaultFmDeviationHz;
    m_fmScale.store(kInputRateHz / (2.0 * std::numbers::pi * dev),
                    std::memory_order_release);
}

void TxMonitorTap::reset() noexcept
{
    resetUnlocked();
    m_resetPending.store(false, std::memory_order_release);
}

void TxMonitorTap::resetUnlocked() noexcept
{
    m_history.fill(0.0F);
    m_historyHead = 0;
    m_phase = 0;
    m_fmPhasePrev = 0.0;
    m_dcIn = 0.0F;
    m_dcOut = 0.0F;
    m_pendingFill = 0;
}

void TxMonitorTap::push(std::span<const float> i, std::span<const float> q) noexcept
{
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    if (m_resetPending.exchange(false, std::memory_order_acq_rel)) {
        resetUnlocked();
    }
    std::size_t offset = 0;
    const std::size_t count = std::min(i.size(), q.size());
    while (offset < count) {
        const std::size_t n = std::min(kMaxBlock, count - offset);
        const std::span<const float> bi = i.subspan(offset, n);
        const std::span<const float> bq = q.subspan(offset, n);
        const std::span<float> audio(m_audio.data(), n);
        switch (demod()) {
        case Demod::Envelope:
            demodEnvelope(bi, bq, audio);
            break;
        case Demod::Fm:
            demodFm(bi, bq, audio, m_fmPhasePrev, m_fmScale.load(std::memory_order_acquire));
            break;
        case Demod::RealLane:
        default:
            demodRealLane(bi, bq, audio);
            break;
        }
        decimateInto(audio);
        offset += n;
    }
}

void TxMonitorTap::decimateInto(std::span<const float> audio) noexcept
{
    const std::array<float, kTaps>& h = coefficientTable();
    for (const float sample : audio) {
        m_history[m_historyHead] = std::isfinite(sample) ? sample : 0.0F;
        m_historyHead = (m_historyHead + 1) % kTaps;
        if (++m_phase < kDecimation) {
            continue;
        }
        m_phase = 0;
        // y = Σ h[k]·x[n-k], newest sample at historyHead-1.
        float y = 0.0F;
        std::size_t idx = (m_historyHead + kTaps - 1) % kTaps;
        for (std::size_t k = 0; k < kTaps; ++k) {
            y += h[k] * m_history[idx];
            idx = (idx + kTaps - 1) % kTaps;
        }
        emitSample(y);
    }
}

void TxMonitorTap::emitSample(float sample) noexcept
{
    // One-pole DC blocker at kDcBlockHz: y[n] = x[n] - x[n-1] + R·y[n-1].
    const float blocked = sample - m_dcIn + kDcBlockPole * m_dcOut;
    m_dcIn = sample;
    m_dcOut = blocked;
    const float scaled = std::clamp(blocked * m_gain.load(std::memory_order_acquire),
                                    -1.0F, 1.0F);
    m_pending[m_pendingFill++] = scaled;
    if (m_pendingFill < kEmitSamples) {
        return;
    }
    m_pendingFill = 0;
    if (m_handler) {
        m_handler(std::span<const float>(m_pending.data(), kEmitSamples));
    }
}

void TxMonitorTap::demodRealLane(std::span<const float> i, std::span<const float> q,
                                 std::span<float> audio) noexcept
{
    (void)q;
    const std::size_t n = std::min({i.size(), q.size(), audio.size()});
    for (std::size_t k = 0; k < n; ++k) {
        audio[k] = i[k];
    }
}

void TxMonitorTap::demodEnvelope(std::span<const float> i, std::span<const float> q,
                                 std::span<float> audio) noexcept
{
    const std::size_t n = std::min({i.size(), q.size(), audio.size()});
    for (std::size_t k = 0; k < n; ++k) {
        audio[k] = std::sqrt(i[k] * i[k] + q[k] * q[k]);
    }
}

void TxMonitorTap::demodFm(std::span<const float> i, std::span<const float> q,
                           std::span<float> audio, double& phasePrev,
                           double scale) noexcept
{
    const std::size_t n = std::min({i.size(), q.size(), audio.size()});
    double prev = phasePrev;
    for (std::size_t k = 0; k < n; ++k) {
        const double phase = std::atan2(static_cast<double>(q[k]),
                                        static_cast<double>(i[k]));
        double diff = phase - prev;
        if (diff > std::numbers::pi) {
            diff -= 2.0 * std::numbers::pi;
        } else if (diff < -std::numbers::pi) {
            diff += 2.0 * std::numbers::pi;
        }
        audio[k] = static_cast<float>(diff * scale);
        prev = phase;
    }
    phasePrev = prev;
}

std::span<const float> TxMonitorTap::coefficients() noexcept
{
    const std::array<float, kTaps>& h = coefficientTable();
    return {h.data(), h.size()};
}

QByteArray txMonitorStereoFrame(std::span<const float> mono24k)
{
    QByteArray frame(static_cast<qsizetype>(mono24k.size() * 2 * sizeof(float)),
                     Qt::Uninitialized);
    auto* out = reinterpret_cast<float*>(frame.data());
    for (const float sample : mono24k) {
        *out++ = sample;
        *out++ = sample;
    }
    return frame;
}

} // namespace AetherSDR::dsp
