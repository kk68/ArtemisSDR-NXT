// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/fsk4/Fsk4FrontEnd.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR::fsk4 {

namespace {

constexpr double kTargetDemodRate = 48000.0;
constexpr double kRrcAlpha = 0.2;
constexpr int kRrcSpanSymbols = 8;

std::vector<float> designLowpass(double rate, double cutoff, int taps)
{
    std::vector<float> h(static_cast<std::size_t>(taps));
    const double fc = cutoff / rate;
    const int mid = taps / 2;
    double sum = 0.0;
    for (int n = 0; n < taps; ++n) {
        const int k = n - mid;
        const double sinc = k == 0 ? 2.0 * fc
            : std::sin(2.0 * std::numbers::pi * fc * k) / (std::numbers::pi * k);
        const double w = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * n / (taps - 1))
            + 0.08 * std::cos(4.0 * std::numbers::pi * n / (taps - 1));
        h[static_cast<std::size_t>(n)] = static_cast<float>(sinc * w);
        sum += sinc * w;
    }
    for (float& v : h)
        v = static_cast<float>(v / sum);
    return h;
}

std::vector<float> designRrc(double sps, double alpha, int spanSymbols)
{
    const int taps = static_cast<int>(std::lround(spanSymbols * sps)) | 1;
    const int mid = taps / 2;
    std::vector<float> h(static_cast<std::size_t>(taps));
    double sum = 0.0;
    for (int n = 0; n < taps; ++n) {
        const double t = (n - mid) / sps;
        double v;
        if (std::abs(t) < 1e-9) {
            v = 1.0 - alpha + 4.0 * alpha / std::numbers::pi;
        } else if (std::abs(std::abs(t) - 1.0 / (4.0 * alpha)) < 1e-9) {
            v = alpha / std::sqrt(2.0)
                * ((1.0 + 2.0 / std::numbers::pi) * std::sin(std::numbers::pi / (4.0 * alpha))
                   + (1.0 - 2.0 / std::numbers::pi) * std::cos(std::numbers::pi / (4.0 * alpha)));
        } else {
            v = (std::sin(std::numbers::pi * t * (1.0 - alpha))
                 + 4.0 * alpha * t * std::cos(std::numbers::pi * t * (1.0 + alpha)))
                / (std::numbers::pi * t * (1.0 - (4.0 * alpha * t) * (4.0 * alpha * t)));
        }
        h[static_cast<std::size_t>(n)] = static_cast<float>(v);
        sum += v;
    }
    for (float& v : h)
        v = static_cast<float>(v / sum);
    return h;
}

} // namespace

FrontEnd::FrontEnd(double inputRateHz, double channelCutoffHz)
    : m_inputRate(inputRateHz)
    , m_decimation(std::max(1, static_cast<int>(std::lround(inputRateHz / kTargetDemodRate))))
    , m_demodRate(inputRateHz / m_decimation)
    , m_sps(m_demodRate / kSymbolRate)
{
    m_taps = designLowpass(m_inputRate, channelCutoffHz, 32 * m_decimation + 1);
    m_history.assign(m_taps.size() * 2, {0.0f, 0.0f});
    m_rrc = designRrc(m_sps, kRrcAlpha, kRrcSpanSymbols);
    m_rrcHistory.assign(m_rrc.size() * 2, 0.0f);
    m_ring.assign(kRingSize, 0.0f);
}

double FrontEnd::channelPowerDb() const noexcept
{
    return 10.0 * std::log10(std::max(m_power, 1e-12));
}

void FrontEnd::reset()
{
    std::fill(m_ring.begin(), m_ring.end(), 0.0f);
    std::fill(m_rrcHistory.begin(), m_rrcHistory.end(), 0.0f);
    m_index = 0;
}

void FrontEnd::process(const std::complex<float>* iq, std::size_t count, double offsetHz,
                       const std::function<void()>& onSample)
{
    const double step = -2.0 * std::numbers::pi * offsetHz / m_inputRate;
    const std::size_t n = m_taps.size();
    const std::size_t nr = m_rrc.size();
    for (std::size_t i = 0; i < count; ++i) {
        const std::complex<float> lo(static_cast<float>(std::cos(m_ncoPhase)),
                                     static_cast<float>(std::sin(m_ncoPhase)));
        m_ncoPhase += step;
        if (m_ncoPhase > std::numbers::pi) m_ncoPhase -= 2.0 * std::numbers::pi;
        else if (m_ncoPhase < -std::numbers::pi) m_ncoPhase += 2.0 * std::numbers::pi;
        const std::complex<float> mixed = iq[i] * lo;

        m_history[m_historyPos] = mixed;
        m_history[m_historyPos + n] = mixed;
        m_historyPos = (m_historyPos + 1) % n;
        if (++m_decimPhase < m_decimation)
            continue;
        m_decimPhase = 0;
        const std::complex<float>* newest = &m_history[m_historyPos];
        std::complex<float> baseband{0.0f, 0.0f};
        for (std::size_t k = 0; k < n; ++k)
            baseband += newest[k] * m_taps[k];

        const double pw = static_cast<double>(std::norm(baseband));
        m_power += (pw - m_power) * (1.0 / (0.05 * m_demodRate));

        // FM discriminator in Hz.
        const std::complex<float> d = baseband * std::conj(m_prev);
        m_prev = baseband;
        float v = static_cast<float>(std::atan2(d.imag(), d.real()) * m_demodRate
                                     / (2.0 * std::numbers::pi));
        if (!std::isfinite(v)) v = 0.0f;

        // Root-raised-cosine matched filter (doubled history, newest nr contiguous).
        m_rrcHistory[m_rrcPos] = v;
        m_rrcHistory[m_rrcPos + nr] = v;
        m_rrcPos = (m_rrcPos + 1) % nr;
        const float* recent = &m_rrcHistory[m_rrcPos];
        float y = 0.0f;
        for (std::size_t k = 0; k < nr; ++k)
            y += recent[k] * m_rrc[k];

        m_ring[static_cast<std::size_t>(m_index) & (kRingSize - 1)] = y;
        ++m_index;
        if (onSample)
            onSample();
    }
}

} // namespace AetherSDR::fsk4
