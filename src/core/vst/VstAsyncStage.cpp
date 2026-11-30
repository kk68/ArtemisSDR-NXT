#include "core/vst/VstAsyncStage.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace AetherSDR::vst {

namespace {

constexpr std::int64_t kLatchLogPeriodNs = 1000000000;   // one latch line per second
constexpr std::chrono::milliseconds kWorkerIdlePoll{100};

std::int64_t nowNs() noexcept
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

VstAsyncStage::VstAsyncStage(QString scope, ChunkCallback callback)
    : m_scope(std::move(scope))
    , m_callback(std::move(callback))
    , m_chunk(static_cast<size_t>(kChunkFrames) * kChannels, 0.0f)
{
    for (Ring* ring : {&m_inRing, &m_outRing, &m_dryRing}) {
        ring->data.assign(static_cast<size_t>(kRingFrames) * kChannels, 0.0f);
    }
    m_worker = std::jthread([this](std::stop_token stop) { workerLoop(stop); });
}

VstAsyncStage::~VstAsyncStage()
{
    m_worker.request_stop();   // the stop_token wait re-checks and returns
    m_workCv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

// ---------------------------------------------------------------------
// Audio thread
// ---------------------------------------------------------------------

void VstAsyncStage::process(float* interleaved, int frames) noexcept
{
    if (interleaved == nullptr || frames <= 0 || frames > kRingFrames) {
        return;
    }
    const std::int64_t now  = nowNs();
    const std::int64_t prev = m_lastProcessNs.exchange(now, std::memory_order_relaxed);
    const bool freshFeed = prev == 0 || (now - prev) > kFreshFeedNs;

    bool dry = false;
    {
        const std::lock_guard<std::mutex> lock(m_ringMutex);
        if (freshFeed || m_beginFeed) {
            // New feed (MOX / stream start after >1 s quiet): pre-prime the
            // wet AND the dry path with silence so wet flows from the first
            // block. The cost is kPrimeFrames of silence at the start of
            // the feed; the gain is no dry -> wet splice in the operator's
            // first words.
            primeLocked();
            m_beginFeed = false;
            ++m_generation;
        }
        if (!m_dryLatched) {
            pushRing(m_inRing, interleaved, frames);
        }
        pushRing(m_dryRing, interleaved, frames);

        if (!m_wetFlowing && m_outRing.count >= kPrimeFrames) {
            m_wetFlowing = true;
        }
        dry = m_dryLatched || !m_wetFlowing || m_outRing.count < frames;
        if (!dry) {
            popRing(m_outRing, interleaved, frames);
            // Advance the matching dry timeline even while wet is used.
            discardRing(m_dryRing, frames);
        } else {
            // Never return to wet during this feed: the worker's backlog no
            // longer describes the same source time as the dry FIFO, and
            // switching back would repeat old speech.
            m_dryLatched = true;
            m_wetFlowing = false;
            clearRing(m_inRing);
            clearRing(m_outRing);
            if (m_dryRing.count >= frames) {
                popRing(m_dryRing, interleaved, frames);
            } else {
                std::fill_n(interleaved, static_cast<size_t>(frames) * kChannels, 0.0f);   // defensive: both rings share the prime
            }
        }
    }
    // The ring count changed under the mutex, so the worker cannot miss
    // this wake-up between its predicate check and its wait.
    m_workCv.notify_one();

    if (dry) {
        m_underrunBlocks.fetch_add(1, std::memory_order_relaxed);
        m_latchLogPending.store(true, std::memory_order_relaxed);   // the worker formats the line
    }
}

// ---------------------------------------------------------------------
// Any thread
// ---------------------------------------------------------------------

void VstAsyncStage::reprime()
{
    {
        const std::lock_guard<std::mutex> lock(m_ringMutex);
        // Give the reconfigured worker the same fixed reserve used at a feed
        // boundary. Both timelines begin with identical silence, so no
        // current/delayed speech splice is possible while the new topology
        // fills its first chunks - and the next block cannot see an empty
        // wet ring and trip the whole-chain dry latch.
        primeLocked();
        m_beginFeed = false;
        ++m_generation;
    }
    m_workCv.notify_one();
    qCInfo(lcVst) << m_scope << "vst-async topology reprime frames=" << kPrimeFrames;
}

void VstAsyncStage::beginFeed()
{
    const std::lock_guard<std::mutex> lock(m_ringMutex);
    m_beginFeed = true;
    m_lastProcessNs.store(0, std::memory_order_relaxed);
}

bool VstAsyncStage::isDryLatched() const
{
    const std::lock_guard<std::mutex> lock(m_ringMutex);
    return m_dryLatched;
}

// ---------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------

void VstAsyncStage::workerLoop(std::stop_token stop)
{
    std::unique_lock<std::mutex> lock(m_ringMutex);
    while (!stop.stop_requested()) {
        // The idle poll is belt and braces only: every ring change is made
        // under m_ringMutex and followed by a notify.
        m_workCv.wait_for(lock, stop, kWorkerIdlePoll, [this] {
            return m_inRing.count >= kChunkFrames || m_latchLogPending.load(std::memory_order_relaxed);
        });
        if (stop.stop_requested()) {
            break;
        }
        if (m_latchLogPending.exchange(false, std::memory_order_relaxed)) {
            lock.unlock();
            logLatchRateLimited();
            lock.lock();
        }
        while (m_inRing.count >= kChunkFrames && !stop.stop_requested()) {
            const std::uint64_t generation = m_generation;
            popRing(m_inRing, m_chunk.data(), kChunkFrames);
            lock.unlock();
            m_callback(m_chunk.data(), kChunkFrames);   // the chain: fail-open, dry on fault
            lock.lock();
            if (m_generation == generation) {
                pushRing(m_outRing, m_chunk.data(), kChunkFrames);
            }
            // else: reprime()/beginFeed() reset the timeline while this
            // chunk was in flight; it belongs to the old one, drop it.
        }
    }
}

void VstAsyncStage::logLatchRateLimited()
{
    const std::int64_t now = nowNs();
    if (m_lastLatchLogNs != 0 && now - m_lastLatchLogNs < kLatchLogPeriodNs) {
        return;
    }
    m_lastLatchLogNs = now;
    qCWarning(lcVst) << m_scope << "vst-async aligned-dry-latched underrunBlocks="
                     << underrunBlocks() << "droppedFrames=" << droppedFrames();
}

// ---------------------------------------------------------------------
// Rings (m_ringMutex held by the caller)
// ---------------------------------------------------------------------

void VstAsyncStage::pushRing(Ring& ring, const float* src, int frames) noexcept
{
    const int overflow = ring.count + frames - kRingFrames;
    if (overflow > 0) {
        // Drop-oldest: keep the freshest audio, bounded latency.
        ring.head  = (ring.head + overflow) % kRingFrames;
        ring.count -= overflow;
        m_droppedFrames.fetch_add(overflow, std::memory_order_relaxed);
    }
    int tail = (ring.head + ring.count) % kRingFrames;
    int remaining = frames;
    while (remaining > 0) {
        const int run = std::min(remaining, kRingFrames - tail);
        std::memcpy(ring.data.data() + static_cast<size_t>(tail) * kChannels, src,
                    static_cast<size_t>(run) * kChannels * sizeof(float));
        src       += static_cast<size_t>(run) * kChannels;
        tail       = (tail + run) % kRingFrames;
        remaining -= run;
    }
    ring.count += frames;
}

void VstAsyncStage::popRing(Ring& ring, float* dst, int frames) noexcept
{
    int remaining = frames;
    while (remaining > 0) {
        const int run = std::min(remaining, kRingFrames - ring.head);
        std::memcpy(dst, ring.data.data() + static_cast<size_t>(ring.head) * kChannels,
                    static_cast<size_t>(run) * kChannels * sizeof(float));
        dst       += static_cast<size_t>(run) * kChannels;
        ring.head  = (ring.head + run) % kRingFrames;
        remaining -= run;
    }
    ring.count -= frames;
}

void VstAsyncStage::discardRing(Ring& ring, int frames) noexcept
{
    const int discard = std::min(frames, ring.count);
    ring.head  = (ring.head + discard) % kRingFrames;
    ring.count -= discard;
}

void VstAsyncStage::clearRing(Ring& ring) noexcept
{
    ring.head  = 0;
    ring.count = 0;
}

void VstAsyncStage::primeLocked() noexcept
{
    clearRing(m_inRing);
    clearRing(m_outRing);
    clearRing(m_dryRing);
    std::fill_n(m_outRing.data.data(), static_cast<size_t>(kPrimeFrames) * kChannels, 0.0f);
    std::fill_n(m_dryRing.data.data(), static_cast<size_t>(kPrimeFrames) * kChannels, 0.0f);
    m_outRing.count = kPrimeFrames;
    m_dryRing.count = kPrimeFrames;
    m_wetFlowing = true;
    m_dryLatched = false;
}

} // namespace AetherSDR::vst
