#pragma once

#include "core/vst/VstLog.h"

#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace AetherSDR::vst {

// DAW-style asynchronous hosting stage for out-of-process plug-ins. Port of
// ArtemisSDR-Next's TxVstChainInsert (src/Artemis.Engine/Audio/) minus the
// mono fold: AetherSDR's chains are stereo end to end.
//
// A bridged 32-bit plug-in answers from another process, and its reply
// time is not bounded by anything the audio thread controls (bench
// 2026-08-24 in Artemis: ~8 ms per 64-frame block for ~0.7 s, 3 s into
// MOX). Hosting it synchronously turns that into pacing resyncs and an
// audible dropout. This stage instead runs the chain on its own worker
// behind input/output rings, so the audio thread only moves samples.
//
// Data path: process() (audio thread, any block size <= kRingFrames)
// pushes the block into the input ring and pops the same count of WET
// frames from the output ring - both under one micro-lock (a few memcpys,
// never plug-in code). The worker pulls kChunkFrames chunks (21.33 ms at
// 48 kHz, 16x a 64-frame cycle) and runs the callback - the chain's
// ordinary synchronous processing of its current snapshot - then refills
// the output ring.
//
// Fail-open ladder:
//   * A fresh feed (first call, or a gap of more than kFreshFeedNs since the
//     last call) primes the wet AND the dry ring with kPrimeFrames of
//     silence, so wet flows from the first block and there is never a
//     dry -> wet splice at the operator's first words.
//   * The dry ring is delayed by exactly the same reserve as the wet ring.
//     If the worker ever exhausts the reserve, the stage latches to that
//     time-aligned dry ring for the rest of the feed. It never switches
//     back to wet mid-feed: the worker's backlog no longer describes the
//     same source time as the dry FIFO, and jumping between the two
//     repeats or skips speech even though every block is valid.
//   * reprime() (a chain topology change) re-primes both timelines instead
//     of emptying them, so bypassing one plug-in mid-feed cannot trip the
//     starvation latch for the whole chain.
//   * Rings are drop-oldest at kRingFrames: the freshest audio wins and the
//     latency stays bounded.
//
// Threading: process() is real-time safe after construction - no
// allocation, one std::mutex held for the copies, one notify. The latch
// transition is reported on lcVst by the WORKER thread ("vst-async
// aligned-dry-latched", rate-limited to one line per second) so the audio
// thread never formats a log message. reprime(), beginFeed() and the
// counters are callable from any thread. The callback runs on the worker
// only; the owner must keep whatever it touches alive until this object
// is destroyed (the destructor stops and joins the worker).
class VstAsyncStage {
public:
    static constexpr int kChannels    = 2;
    static constexpr int kChunkFrames = 1024;    // worker block: 21.33 ms at 48 kHz
    static constexpr int kPrimeFrames = 4096;    // wet reserve ~85 ms at 48 kHz
    static constexpr int kRingFrames  = 16384;   // ~341 ms; drop-oldest beyond
    // Reported pipeline latency: the primed reserve is the fixed stream
    // delay; one chunk on top budgets the worker's quantum.
    static constexpr int kPipelineLatencyFrames = kChunkFrames + kPrimeFrames;
    static constexpr std::int64_t kFreshFeedNs = 1000000000;   // >1 s quiet = new feed

    // Processes one interleaved stereo chunk in place; `frames` is always
    // kChunkFrames. Runs on the worker thread.
    using ChunkCallback = std::function<void(float* interleaved, int frames)>;

    VstAsyncStage(QString scope, ChunkCallback callback);
    ~VstAsyncStage();

    VstAsyncStage(const VstAsyncStage&)            = delete;
    VstAsyncStage& operator=(const VstAsyncStage&) = delete;

    // ---- audio thread ------------------------------------------------
    // In-place, interleaved stereo. Never blocks on plug-in code.
    void process(float* interleaved, int frames) noexcept;

    // ---- any thread ----------------------------------------------------
    // Topology changed: re-prime both timelines with the fixed reserve and
    // clear the latch; a chunk already in flight on the worker is dropped.
    void reprime();
    // Start a new feed on the next process() call regardless of the time
    // gap (clears rings, the latch and the prime).
    void beginFeed();

    bool          isDryLatched() const;
    std::int64_t  underrunBlocks() const noexcept { return m_underrunBlocks.load(std::memory_order_relaxed); }
    std::int64_t  droppedFrames() const noexcept { return m_droppedFrames.load(std::memory_order_relaxed); }
    int           latencySamples() const noexcept { return kPipelineLatencyFrames; }

private:
    // Interleaved stereo ring: `head` and `count` are in frames.
    struct Ring {
        std::vector<float> data;
        int head{0};
        int count{0};
    };

    void  workerLoop(std::stop_token stop);
    void  pushRing(Ring& ring, const float* src, int frames) noexcept;
    static void popRing(Ring& ring, float* dst, int frames) noexcept;
    static void discardRing(Ring& ring, int frames) noexcept;
    static void clearRing(Ring& ring) noexcept;
    void  primeLocked() noexcept;   // m_ringMutex held
    void  logLatchRateLimited();

    const QString m_scope;
    ChunkCallback m_callback;

    mutable std::mutex          m_ringMutex;
    std::condition_variable_any m_workCv;   // _any: waits on a std::stop_token
    Ring m_inRing;
    Ring m_outRing;
    Ring m_dryRing;
    bool m_wetFlowing{false};
    bool m_dryLatched{false};
    bool m_beginFeed{true};
    std::uint64_t m_generation{0};   // bumped by reprime()/beginFeed(); stale chunks are dropped

    std::vector<float> m_chunk;      // worker scratch, kChunkFrames * kChannels

    std::atomic<std::int64_t> m_lastProcessNs{0};
    std::atomic<std::int64_t> m_underrunBlocks{0};
    std::atomic<std::int64_t> m_droppedFrames{0};
    std::atomic<bool>         m_latchLogPending{false};
    std::int64_t              m_lastLatchLogNs{0};   // worker thread only

    std::jthread m_worker;   // declared last: joined before the rings die
};

} // namespace AetherSDR::vst
