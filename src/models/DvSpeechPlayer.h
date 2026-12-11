// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Plays decoded digital-voice speech in place of a slice's audio. The IQ
// thread pushes 8 kHz PCM as frames are decoded; the slice audio path calls
// substitute() and gets decoded speech during a call and silence otherwise;
// the slice's own audio comes back when the session stops.
// Thread-safe between one pushing thread and one audio thread.

#include <chrono>
#include <cstddef>
#include <deque>
#include <mutex>

namespace AetherSDR {

class DvSpeechPlayer {
public:
    static constexpr double kSpeechRate = 8000.0;

    // 160 samples (20 ms) at 8 kHz, as a codec plugin returns them.
    void push(const short* pcm, std::size_t samples);

    // The receiver is locked to a digital signal right now (call from the IQ
    // thread as often as convenient). Between calls the slice is muted instead
    // of playing the raw digital buzz.
    void markDigital();

    // Fills `frames` interleaved stereo frames at `rate` with decoded speech
    // while a call plays and with silence otherwise: while digital receive
    // runs, the slice's own FM audio is never heard.
    bool substitute(float* stereo, std::size_t frames, double rate);

    // Levels while speech played since the last call (dBFS): the slice's own
    // FM audio it replaced, and the speech as played. Resets them.
    struct Levels { double fmDb{-120.0}; double speechDb{-120.0}; double gain{1.0}; };
    Levels takeLevels();

private:
    static constexpr std::size_t kPrebuffer = 960;          // 120 ms of jitter cover
    static constexpr std::size_t kMaxQueued = 8000;         // never more than 1 s behind
    static constexpr auto kHangTime = std::chrono::milliseconds(300);
    static constexpr auto kDigitalHold = std::chrono::milliseconds(500);

    std::mutex m_mutex;
    std::deque<float> m_speech;                              // guarded
    std::chrono::steady_clock::time_point m_lastVoice{};     // guarded
    std::chrono::steady_clock::time_point m_lastDigital{};   // guarded
    bool m_playing{false};                                   // audio thread
    double m_phase{0.0};                                     // audio thread
    float m_previous{0.0f};                                  // audio thread
    // Codec speech is far quieter than FM-demodulated audio at full
    // deviation; it is brought up to the slice's own FM level so the AF
    // control sets both alike. Smoothed RMS of each, while speech plays.
    double m_fmMs{0.0};                                      // guarded
    double m_speechMs{0.0};                                  // guarded
    double m_gain{256.0};                                      // guarded
    double m_fmSum{0.0}, m_outSum{0.0};                      // guarded
    std::size_t m_levelSamples{0};                           // guarded
};

} // namespace AetherSDR
