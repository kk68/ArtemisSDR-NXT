#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace AetherSDR {

// Plays rendered speech (or any 48 kHz mono clip) into the head of the host
// TX voice path, in place of the microphone, so it goes through the same
// channel strip, limiter, MON tap and PureSignal as the operator's own voice.
// Sibling of ClientTxTestTone, which sits one line later in
// TxVoiceProcessor::processWorkBuffer and still wins when both are enabled.
//
// Threading: the GUI thread enqueues clips and flips flags; the audio thread
// consumes them in process(). The hand-off is a fixed-size single-producer /
// single-consumer ring of owned clip pointers, so neither side blocks and no
// mutex is ever taken on the audio thread. A clip is released on the audio
// thread when it drains (or on flush), which is acceptable here: the "audio
// thread" is AudioEngine's QThread event loop, not a device callback, and the
// rest of that path already allocates.
//
// Clips are queued in order, which is how a long over is streamed: the
// controller renders sentence by sentence and enqueues each as it arrives
// while the first is already on the air.
class ClientTxSpeechSource {
public:
    static constexpr int kQueueSlots = 64;
    static constexpr double kDefaultSampleRate = 48000.0;

    struct Clip {
        std::vector<float> mono;   // at the DSP rate handed to prepare()
        uint32_t sequence = 0;     // caller's tag, reported through lastFinishedSequence()
        bool fadeEdges = true;    // false for contiguous streaming PCM chunks
        uint32_t generation = 0;   // assigned by enqueue(), separates Stop/restart
    };

    ClientTxSpeechSource();
    ~ClientTxSpeechSource();

    ClientTxSpeechSource(const ClientTxSpeechSource&) = delete;
    ClientTxSpeechSource& operator=(const ClientTxSpeechSource&) = delete;

    void prepare(double sampleRate);
    double sampleRate() const noexcept { return m_sampleRate; }

    // GUI thread. While enabled and a clip is queued, process() REPLACES the
    // mic buffer with the clip; while enabled and idle it replaces it with
    // silence, so room noise never leaks between sentences. Disabled, the
    // source is a no-op and the microphone passes through untouched.
    void setEnabled(bool on) noexcept;
    bool isEnabled() const noexcept;

    // Gain applied to the clip, dBFS relative to the clip's own full scale.
    void  setLevelDb(float db) noexcept;   // -40..0
    float levelDb() const noexcept;

    // GUI thread. Takes ownership. Returns false (and frees the clip) when the
    // ring is full; the caller should retry after some audio has drained.
    bool enqueue(std::unique_ptr<Clip> clip) noexcept;

    // GUI thread. Drops the current clip and everything queued at the next
    // process() call, with a short fade so the transmitter does not click.
    void flush() noexcept;

    // GUI-thread observability, all lock-free.
    bool     isPlaying() const noexcept;          // a clip is currently being rendered
    int      queuedClips() const noexcept;        // not yet started
    uint32_t lastFinishedSequence() const noexcept;
    uint64_t framesRendered() const noexcept;     // total speech frames put on the path

    // Audio thread. Overwrites `frames` interleaved frames of `channels`
    // (1 or 2) with the clip (duplicated to both channels) or silence.
    void process(float* interleaved, int frames, int channels) noexcept;

    // Audio thread (TxVoiceProcessor::reset). Drops state and queued clips.
    void reset() noexcept;

private:
    void recacheIfDirty() noexcept;
    bool takeNextClip() noexcept;
    void dropAllQueued() noexcept;

    struct Atomics {
        std::atomic<bool>     enabled{false};
        std::atomic<float>    levelDb{-6.0f};
        std::atomic<uint64_t> version{0};
        std::atomic<uint32_t> flushRequests{0};
    };
    struct Cached {
        bool  enabled{false};
        float gain{0.5f};
    };

    // SPSC ring: producer writes slot[head], consumer reads slot[tail].
    std::atomic<Clip*>    m_ring[kQueueSlots];
    std::atomic<uint32_t> m_head{0};   // producer
    std::atomic<uint32_t> m_tail{0};   // consumer

    Atomics  m_atomics;
    Cached   m_cached;
    uint64_t m_cachedVersion{static_cast<uint64_t>(-1)};
    uint32_t m_flushSeen{0};
    double   m_sampleRate{kDefaultSampleRate};
    int      m_fadeFrames{240};        // 5 ms at 48 k

    std::unique_ptr<Clip> m_active;    // audio thread only
    size_t   m_activePos{0};
    float    m_lastSample{0.0f};       // for the click-free flush fade

    std::atomic<bool>     m_playing{false};
    std::atomic<uint32_t> m_lastFinished{0};
    std::atomic<uint64_t> m_framesRendered{0};
};

} // namespace AetherSDR
