// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Host-side D-STAR receiver for radios whose DSP runs on the PC (SunSDR).
//
// IQ in (the receiver's wideband IQ plus the slice's offset from its centre),
// D-STAR out: radio header, 20-character message, AMBE voice frames and end of
// transmission. Mix to the slice, low-pass and decimate to 48 kS/s, FM
// discriminator, 4800 baud clock recovery, hard bits into CRDV (header FEC,
// sync, framing). No AMBE codec here: voice frames are handed to the caller.
//
// Not thread-safe: one thread calls process(); callbacks run on that thread.

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace AetherSDR::dstar {

struct RxHeader {
    std::string myCall;     // 8 characters, trailing spaces trimmed
    std::string suffix;     // 4
    std::string urCall;     // 8
    std::string rpt1;       // 8
    std::string rpt2;       // 8
    std::array<std::uint8_t, 3> flags{};
};

struct RxStats {
    std::uint64_t headers{0};
    std::uint64_t voiceFrames{0};
    std::uint64_t messages{0};
    std::uint64_t ends{0};
    std::uint64_t timeouts{0};
};

class IqReceiver {
public:
    struct Callbacks {
        std::function<void(const RxHeader&)> header;
        std::function<void(const std::string&)> message;
        std::function<void(const std::uint8_t* ambe9)> voice;
        std::function<void()> end;
    };

    IqReceiver(double inputRateHz, Callbacks callbacks);
    ~IqReceiver();
    IqReceiver(const IqReceiver&) = delete;
    IqReceiver& operator=(const IqReceiver&) = delete;

    // offsetHz: slice frequency minus the IQ centre frequency.
    void process(const std::complex<float>* iq, std::size_t count, double offsetHz);
    void reset();

    [[nodiscard]] const RxStats& stats() const noexcept { return m_stats; }
    [[nodiscard]] double demodRateHz() const noexcept { return m_demodRate; }

private:
    struct Air;   // one CRDV receiver per polarity

    void demodSample(std::complex<float> baseband);
    void pushBit(std::uint8_t bit);
    void onHeader(Air& air, const RxHeader& header);
    void onVoice(Air& air, const std::uint8_t* ambe, const std::uint8_t* slow, bool dataSync);
    void onEnd(Air& air);

    double m_inputRate;
    int m_decimation;
    double m_demodRate;
    double m_samplesPerBit;
    Callbacks m_callbacks;

    // Mixer + decimating channel filter.
    double m_ncoPhase{0.0};
    std::vector<float> m_taps;
    std::vector<std::complex<float>> m_history;   // circular, size == taps
    std::size_t m_historyPos{0};
    int m_decimPhase{0};

    // Discriminator, DC tracking, clock recovery.
    std::complex<float> m_prev{1.0f, 0.0f};
    float m_dc{0.0f};
    float m_lastValue{0.0f};
    double m_bitPhase{0.0};          // 0..1, 0 = bit boundary
    std::vector<float> m_window;     // recent discriminator values, one bit long
    std::size_t m_windowPos{0};
    bool m_decided{false};

    std::unique_ptr<Air> m_normal;
    std::unique_ptr<Air> m_inverted;
    Air* m_active{nullptr};          // the polarity that delivered the header
    std::uint64_t m_samplesSinceVoice{0};
    std::string m_lastMessage;
    RxStats m_stats;
};

} // namespace AetherSDR::dstar
