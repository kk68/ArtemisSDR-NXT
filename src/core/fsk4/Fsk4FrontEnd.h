// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Shared receive front end for 4800-baud 4FSK digital voice (DMR, YSF/C4FM):
// mix the slice to 0 Hz, low-pass and decimate to about 48 kS/s, FM
// discriminator in Hz, root-raised-cosine matched filter (alpha 0.2), and a
// ring of the filtered samples indexed by absolute sample number. Symbol
// timing, levels and polarity are the protocol decoder's business.
//
// Not thread-safe: one thread calls process().

#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace AetherSDR::fsk4 {

class FrontEnd {
public:
    static constexpr double kSymbolRate = 4800.0;
    static constexpr std::size_t kRingSize = 16384;   // > 3 YSF frames at 48 kS/s

    explicit FrontEnd(double inputRateHz, double channelCutoffHz = 6250.0);

    // offsetHz: slice frequency minus the IQ centre frequency. onSample runs
    // after each new filtered sample is in the ring.
    void process(const std::complex<float>* iq, std::size_t count, double offsetHz,
                 const std::function<void()>& onSample);
    void reset();

    // Filtered discriminator output in Hz; 0 outside what the ring holds.
    [[nodiscard]] float at(std::int64_t index) const
    {
        if (index < 0 || index >= m_index || m_index - index >= static_cast<std::int64_t>(kRingSize))
            return 0.0f;
        return m_ring[static_cast<std::size_t>(index) & (kRingSize - 1)];
    }
    [[nodiscard]] std::int64_t written() const noexcept { return m_index; }
    [[nodiscard]] double sps() const noexcept { return m_sps; }
    [[nodiscard]] double demodRateHz() const noexcept { return m_demodRate; }
    // Power in the channel (after the channel filter), dB full scale,
    // smoothed over about 50 ms. For signal-triggered diagnostics.
    [[nodiscard]] double channelPowerDb() const noexcept;

private:
    double m_inputRate;
    int m_decimation;
    double m_demodRate;
    double m_sps;

    double m_ncoPhase{0.0};
    std::vector<float> m_taps;
    std::vector<std::complex<float>> m_history;
    std::size_t m_historyPos{0};
    int m_decimPhase{0};

    std::complex<float> m_prev{1.0f, 0.0f};
    std::vector<float> m_rrc;
    std::vector<float> m_rrcHistory;
    std::size_t m_rrcPos{0};

    std::vector<float> m_ring;
    std::int64_t m_index{0};
    double m_power{1e-12};
};

} // namespace AetherSDR::fsk4
