#include "core/ClientTxSpeechSource.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

ClientTxSpeechSource::ClientTxSpeechSource()
{
    for (auto& slot : m_ring) {
        slot.store(nullptr, std::memory_order_relaxed);
    }
}

ClientTxSpeechSource::~ClientTxSpeechSource()
{
    dropAllQueued();
}

void ClientTxSpeechSource::prepare(double sampleRate)
{
    if (sampleRate > 0.0) {
        m_sampleRate = sampleRate;
    }
    m_fadeFrames = std::max(1, static_cast<int>(std::lround(m_sampleRate * 0.005)));
    reset();
}

void ClientTxSpeechSource::setEnabled(bool on) noexcept
{
    m_atomics.enabled.store(on, std::memory_order_relaxed);
    m_atomics.version.fetch_add(1, std::memory_order_release);
}

bool ClientTxSpeechSource::isEnabled() const noexcept
{
    return m_atomics.enabled.load(std::memory_order_relaxed);
}

void ClientTxSpeechSource::setLevelDb(float db) noexcept
{
    m_atomics.levelDb.store(std::clamp(db, -40.0f, 0.0f), std::memory_order_relaxed);
    m_atomics.version.fetch_add(1, std::memory_order_release);
}

float ClientTxSpeechSource::levelDb() const noexcept
{
    return m_atomics.levelDb.load(std::memory_order_relaxed);
}

bool ClientTxSpeechSource::enqueue(std::unique_ptr<Clip> clip) noexcept
{
    if (!clip) {
        return false;
    }
    const uint32_t head = m_head.load(std::memory_order_relaxed);
    const uint32_t tail = m_tail.load(std::memory_order_acquire);
    if (head - tail >= static_cast<uint32_t>(kQueueSlots)) {
        return false;   // full; unique_ptr frees the clip
    }
    clip->generation = m_atomics.flushRequests.load(std::memory_order_acquire);
    m_ring[head % kQueueSlots].store(clip.release(), std::memory_order_release);
    m_head.store(head + 1, std::memory_order_release);
    return true;
}

void ClientTxSpeechSource::flush() noexcept
{
    m_atomics.flushRequests.fetch_add(1, std::memory_order_release);
}

bool ClientTxSpeechSource::isPlaying() const noexcept
{
    return m_playing.load(std::memory_order_relaxed);
}

int ClientTxSpeechSource::queuedClips() const noexcept
{
    const uint32_t head = m_head.load(std::memory_order_acquire);
    const uint32_t tail = m_tail.load(std::memory_order_acquire);
    return static_cast<int>(head - tail);
}

uint32_t ClientTxSpeechSource::lastFinishedSequence() const noexcept
{
    return m_lastFinished.load(std::memory_order_relaxed);
}

uint64_t ClientTxSpeechSource::framesRendered() const noexcept
{
    return m_framesRendered.load(std::memory_order_relaxed);
}

void ClientTxSpeechSource::recacheIfDirty() noexcept
{
    const uint64_t v = m_atomics.version.load(std::memory_order_acquire);
    if (v == m_cachedVersion) {
        return;
    }
    m_cachedVersion = v;
    m_cached.enabled = m_atomics.enabled.load(std::memory_order_relaxed);
    m_cached.gain = std::pow(10.0f, m_atomics.levelDb.load(std::memory_order_relaxed) / 20.0f);
}

bool ClientTxSpeechSource::takeNextClip() noexcept
{
    const uint32_t tail = m_tail.load(std::memory_order_relaxed);
    const uint32_t head = m_head.load(std::memory_order_acquire);
    if (tail == head) {
        return false;
    }
    Clip* clip = m_ring[tail % kQueueSlots].exchange(nullptr, std::memory_order_acq_rel);
    m_tail.store(tail + 1, std::memory_order_release);
    if (clip == nullptr) {
        return false;
    }
    m_active.reset(clip);
    m_activePos = 0;
    return true;
}

void ClientTxSpeechSource::dropAllQueued() noexcept
{
    while (takeNextClip()) {
        m_active.reset();
    }
    m_active.reset();
    m_activePos = 0;
}

void ClientTxSpeechSource::reset() noexcept
{
    dropAllQueued();
    m_flushSeen = m_atomics.flushRequests.load(std::memory_order_acquire);
    m_lastSample = 0.0f;
    m_playing.store(false, std::memory_order_relaxed);
}

void ClientTxSpeechSource::process(float* interleaved, int frames, int channels) noexcept
{
    recacheIfDirty();
    if (interleaved == nullptr || frames <= 0 || channels < 1 || channels > 2) {
        return;
    }

    // A flush drops everything queued and fades the last sample to zero so
    // the abrupt stop does not put a click on the air.
    const uint32_t flushReq = m_atomics.flushRequests.load(std::memory_order_acquire);
    if (flushReq != m_flushSeen) {
        m_flushSeen = flushReq;
        if (m_active) {
            m_lastFinished.store(m_active->sequence, std::memory_order_relaxed);
        }
        // Stop and a new over may both arrive before the next audio block.
        // Discard only clips from before that Stop, preserving the new over.
        if (m_active && m_active->generation != flushReq) {
            m_active.reset();
        }
        while (!m_active && takeNextClip()) {
            if (m_active->generation == flushReq) {
                break;
            }
            m_active.reset();
        }
        const int fade = std::min(frames, m_fadeFrames);
        for (int i = 0; i < frames; ++i) {
            const float s = i < fade
                ? m_lastSample * (1.0f - static_cast<float>(i + 1) / static_cast<float>(fade))
                : 0.0f;
            for (int c = 0; c < channels; ++c) {
                interleaved[i * channels + c] = s;
            }
        }
        m_lastSample = 0.0f;
        m_playing.store(m_active != nullptr, std::memory_order_relaxed);
        return;
    }

    if (!m_cached.enabled) {
        // Disabled: the microphone passes through. Forget any clip we were
        // in the middle of so a re-enable does not resume mid-word.
        if (m_active) {
            m_lastFinished.store(m_active->sequence, std::memory_order_relaxed);
            m_active.reset();
            m_activePos = 0;
        }
        m_playing.store(false, std::memory_order_relaxed);
        return;
    }

    const float gain = m_cached.gain;
    for (int i = 0; i < frames; ++i) {
        if (!m_active || m_activePos >= m_active->mono.size()) {
            if (m_active) {
                m_lastFinished.store(m_active->sequence, std::memory_order_relaxed);
                m_active.reset();
                m_activePos = 0;
            }
            takeNextClip();
        }
        float s = 0.0f;
        if (m_active && m_activePos < m_active->mono.size()) {
            const size_t n = m_active->mono.size();
            s = m_active->mono[m_activePos] * gain;
            // Short raised edges at the start and end of every clip.
            const size_t pos = m_activePos;
            const size_t fade = static_cast<size_t>(m_fadeFrames);
            if (m_active->fadeEdges && pos < fade) {
                s *= static_cast<float>(pos + 1) / static_cast<float>(fade);
            } else if (m_active->fadeEdges && n - pos <= fade) {
                s *= static_cast<float>(n - pos) / static_cast<float>(fade);
            }
            ++m_activePos;
            m_framesRendered.fetch_add(1, std::memory_order_relaxed);
        }
        if (!std::isfinite(s)) {
            s = 0.0f;
        }
        for (int c = 0; c < channels; ++c) {
            interleaved[i * channels + c] = s;
        }
        m_lastSample = s;
    }
    m_playing.store(m_active != nullptr, std::memory_order_relaxed);
}

} // namespace AetherSDR
