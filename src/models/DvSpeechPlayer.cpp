// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/DvSpeechPlayer.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

void DvSpeechPlayer::push(const short* pcm, std::size_t samples)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    for (std::size_t i = 0; i < samples; ++i)
        m_speech.push_back(pcm[i] / 32768.0f);
    while (m_speech.size() > kMaxQueued)
        m_speech.pop_front();
    m_lastVoice = std::chrono::steady_clock::now();
}

void DvSpeechPlayer::markDigital()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_lastDigital = std::chrono::steady_clock::now();
}

bool DvSpeechPlayer::substitute(float* stereo, std::size_t frames, double rate)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    const bool recent = now - m_lastVoice < kHangTime;
    if (!m_playing) {
        if (!recent) {
            // Digital receive owns the slice: no decoded speech means silence,
            // never the raw digital buzz (or anything else on the channel).
            std::fill(stereo, stereo + 2 * frames, 0.0f);
            return true;
        }
        if (m_speech.size() < kPrebuffer) {
            std::fill(stereo, stereo + 2 * frames, 0.0f);     // mute the buzz meanwhile
            return true;
        }
        m_playing = true;
        m_phase = 0.0;
    }
    // The FM audio being replaced, for level matching.
    double fmSum = 0.0;
    for (std::size_t i = 0; i < 2 * frames; ++i)
        fmSum += static_cast<double>(stereo[i]) * stereo[i];
    const double fmMs = frames ? fmSum / (2.0 * frames) : 0.0;
    // 8 kHz to the slice rate by linear interpolation, mono to both channels.
    const double step = kSpeechRate / rate;
    for (std::size_t i = 0; i < frames; ++i) {
        float out = 0.0f;
        if (!m_speech.empty()) {
            const float next = m_speech.front();
            out = m_previous + (next - m_previous) * static_cast<float>(m_phase);
            m_phase += step;
            while (m_phase >= 1.0 && !m_speech.empty()) {
                m_phase -= 1.0;
                m_previous = m_speech.front();
                m_speech.pop_front();
            }
        }
        stereo[2 * i] = out;
        stereo[2 * i + 1] = out;
    }
    // A fixed gain, not an AGC: an AGC chasing quiet or damaged frames
    // pumps up noise. Codec speech peaks near -24 dBFS; the slice's FM audio
    // runs near +10 dBFS before AF, so x24 (+28 dB) puts speech a few dB
    // under it and the AF control sets both alike.
    const float g = static_cast<float>(m_gain);
    double outSum = 0.0;
    for (std::size_t i = 0; i < 2 * frames; ++i) {
        stereo[i] = stereo[i] * g;   // same scale as the FM audio: AF follows
        outSum += static_cast<double>(stereo[i]) * stereo[i];
    }
    m_fmSum += fmSum;
    m_outSum += outSum;
    m_levelSamples += 2 * frames;
    if (m_speech.empty() && !recent) {
        m_playing = false;                                    // call over: hand the slice back
        m_previous = 0.0f;
    }
    return true;
}

DvSpeechPlayer::Levels DvSpeechPlayer::takeLevels()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    Levels l;
    auto db = [this](double sum) {
        return m_levelSamples && sum > 0.0
            ? 10.0 * std::log10(sum / static_cast<double>(m_levelSamples)) : -120.0;
    };
    l.fmDb = db(m_fmSum);
    l.speechDb = db(m_outSum);
    l.gain = m_gain;
    m_fmSum = m_outSum = 0.0;
    m_levelSamples = 0;
    return l;
}

} // namespace AetherSDR
