#include "StreamOutputMixer.h"

#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR {

namespace {

// The RX and TX feeds are speech-band audio heading for a video stream, not a
// measurement path: the wide transition band keeps r8brain's filter short
// (tens of taps) so the extra group delay stays a few milliseconds.
constexpr double kTransitionBandPercent = 10.0;
constexpr int    kChannels = 2;
constexpr float  kInt16Scale = 1.0f / 32768.0f;

} // namespace

// ─── Fifo ────────────────────────────────────────────────────────────────────

void StreamOutputMixer::Fifo::resize(int frames)
{
    capacityFrames = std::max(0, frames);
    data.assign(static_cast<size_t>(capacityFrames) * kChannels, 0.0f);
    clear();
}

int StreamOutputMixer::Fifo::push(const float* interleaved, int frames)
{
    if (capacityFrames <= 0 || frames <= 0) {
        return 0;
    }
    int dropped = 0;
    if (frames >= capacityFrames) {
        // The block alone exceeds the cap: keep only its newest tail.
        dropped = count + (frames - capacityFrames);
        interleaved += static_cast<size_t>(frames - capacityFrames) * kChannels;
        frames = capacityFrames;
        clear();
    } else if (count + frames > capacityFrames) {
        // Drop-oldest: advance the read pointer past what will not fit so the
        // stream stays live (bounded latency) instead of stalling.
        dropped = count + frames - capacityFrames;
        readFrame = (readFrame + dropped) % capacityFrames;
        count -= dropped;
    }

    int writeFrame = (readFrame + count) % capacityFrames;
    int remaining = frames;
    const float* src = interleaved;
    while (remaining > 0) {
        const int span = std::min(remaining, capacityFrames - writeFrame);
        std::memcpy(data.data() + static_cast<size_t>(writeFrame) * kChannels,
                    src,
                    static_cast<size_t>(span) * kChannels * sizeof(float));
        src += static_cast<size_t>(span) * kChannels;
        writeFrame = (writeFrame + span) % capacityFrames;
        remaining -= span;
    }
    count += frames;
    return dropped;
}

int StreamOutputMixer::Fifo::popAdd(float* out, int frames)
{
    const int take = std::min(frames, count);
    int remaining = take;
    float* dst = out;
    while (remaining > 0) {
        const int span = std::min(remaining, capacityFrames - readFrame);
        const float* src = data.data() + static_cast<size_t>(readFrame) * kChannels;
        const int samples = span * kChannels;
        for (int i = 0; i < samples; ++i) {
            dst[i] += src[i];
        }
        dst += samples;
        readFrame = (readFrame + span) % capacityFrames;
        remaining -= span;
    }
    count -= take;
    return take;
}

// ─── Mixer ───────────────────────────────────────────────────────────────────

StreamOutputMixer::StreamOutputMixer() = default;
StreamOutputMixer::~StreamOutputMixer() = default;

void StreamOutputMixer::prepare(int targetRateHz,
                                int rxSourceRateHz,
                                int txSourceRateHz,
                                int fifoMs,
                                int maxInputFrames)
{
    m_targetRate = std::max(0, targetRateHz);
    m_fifoMs = std::max(10, fifoMs);
    m_maxInputFrames = std::max(64, maxInputFrames);
    if (m_targetRate <= 0) {
        return;
    }

    const int fifoFrames = static_cast<int>(
        (static_cast<long long>(m_targetRate) * m_fifoMs) / 1000);
    m_rx.resize(fifoFrames);
    m_tx.resize(fifoFrames);

    buildFeed(m_rxFeed, rxSourceRateHz);
    buildFeed(m_txFeed, txSourceRateHz);
    m_stats = Stats{};
}

void StreamOutputMixer::buildFeed(Feed& feed, int sourceRate)
{
    feed.sourceRate = std::max(1, sourceRate);
    if (feed.sourceRate != m_targetRate) {
        // Independent L/R instances keep any per-channel pan intact; the
        // mono-collapsing Resampler helpers are wrong for a listener feed.
        feed.left = std::make_unique<Resampler>(
            feed.sourceRate, m_targetRate, m_maxInputFrames, kTransitionBandPercent);
        feed.right = std::make_unique<Resampler>(
            feed.sourceRate, m_targetRate, m_maxInputFrames, kTransitionBandPercent);
    } else {
        feed.left.reset();
        feed.right.reset();
    }

    // Size once for the largest block; steady state then never reallocates.
    const int maxOutFrames = static_cast<int>(std::ceil(
        static_cast<double>(m_maxInputFrames) * m_targetRate / feed.sourceRate)) + 64;
    feed.leftIn.assign(static_cast<size_t>(m_maxInputFrames), 0.0f);
    feed.rightIn.assign(static_cast<size_t>(m_maxInputFrames), 0.0f);
    feed.leftOut.reserve(maxOutFrames * static_cast<int>(sizeof(float)));
    feed.rightOut.reserve(maxOutFrames * static_cast<int>(sizeof(float)));
    feed.interleaved.assign(static_cast<size_t>(maxOutFrames) * kChannels, 0.0f);
}

void StreamOutputMixer::reset()
{
    m_rx.clear();
    m_tx.clear();
    for (Feed* feed : {&m_rxFeed, &m_txFeed}) {
        if (feed->left) {
            feed->left->reset();
        }
        if (feed->right) {
            feed->right->reset();
        }
    }
}

void StreamOutputMixer::setGainDb(float db)
{
    const float clamped = std::clamp(db, -60.0f, 20.0f);
    m_gainDb.store(clamped, std::memory_order_relaxed);
    m_gainLinear.store(std::pow(10.0f, clamped / 20.0f), std::memory_order_relaxed);
}

void StreamOutputMixer::pushRx(const float* interleavedStereo, int frames, int rateHz)
{
    if (!isPrepared() || !interleavedStereo || frames <= 0 || rateHz <= 0) {
        return;
    }
    if (rateHz != m_rxFeed.sourceRate) {
        // Only expected when the RX output device rate changes underneath us.
        ++m_stats.resamplerRebuilds;
        buildFeed(m_rxFeed, rateHz);
    }
    m_stats.rxFramesIn += static_cast<std::uint64_t>(frames);

    // Blocks bigger than prepared are processed in prepared-size pieces so
    // the scratch vectors never grow on the audio thread.
    int offset = 0;
    while (offset < frames) {
        const int span = std::min(frames - offset, m_maxInputFrames);
        if (offset == 0 && span < frames) {
            ++m_stats.oversizeBlocks;
        }
        const float* src = interleavedStereo + static_cast<size_t>(offset) * kChannels;
        for (int i = 0; i < span; ++i) {
            m_rxFeed.leftIn[static_cast<size_t>(i)]  = src[i * 2];
            m_rxFeed.rightIn[static_cast<size_t>(i)] = src[i * 2 + 1];
        }
        resampleAndQueue(m_rxFeed, span, m_rx, m_stats.rxDroppedFrames);
        offset += span;
    }
}

void StreamOutputMixer::pushTx(const std::int16_t* interleavedStereo, int frames, int rateHz)
{
    if (!isPrepared() || !interleavedStereo || frames <= 0 || rateHz <= 0) {
        return;
    }
    if (rateHz != m_txFeed.sourceRate) {
        ++m_stats.resamplerRebuilds;
        buildFeed(m_txFeed, rateHz);
    }
    m_stats.txFramesIn += static_cast<std::uint64_t>(frames);

    int offset = 0;
    while (offset < frames) {
        const int span = std::min(frames - offset, m_maxInputFrames);
        if (offset == 0 && span < frames) {
            ++m_stats.oversizeBlocks;
        }
        const std::int16_t* src =
            interleavedStereo + static_cast<size_t>(offset) * kChannels;
        for (int i = 0; i < span; ++i) {
            m_txFeed.leftIn[static_cast<size_t>(i)]  = src[i * 2] * kInt16Scale;
            m_txFeed.rightIn[static_cast<size_t>(i)] = src[i * 2 + 1] * kInt16Scale;
        }
        resampleAndQueue(m_txFeed, span, m_tx, m_stats.txDroppedFrames);
        offset += span;
    }
}

void StreamOutputMixer::resampleAndQueue(Feed& feed, int frames, Fifo& fifo,
                                         std::uint64_t& droppedCounter)
{
    const float* left = feed.leftIn.data();
    const float* right = feed.rightIn.data();
    int outFrames = frames;
    if (feed.left && feed.right) {
        const int l = feed.left->process(feed.leftIn.data(), frames, feed.leftOut);
        const int r = feed.right->process(feed.rightIn.data(), frames, feed.rightOut);
        // Two identical converters fed identical counts emit identical
        // counts; min() only guards the arithmetic, it never trims audio.
        outFrames = std::min(l, r);
        if (outFrames <= 0) {
            return;
        }
        left = reinterpret_cast<const float*>(feed.leftOut.constData());
        right = reinterpret_cast<const float*>(feed.rightOut.constData());
    }

    if (static_cast<size_t>(outFrames) * kChannels > feed.interleaved.size()) {
        // Should not happen after prepare(); counted rather than silently
        // resized so the diagnostics make it visible.
        ++m_stats.oversizeBlocks;
        feed.interleaved.resize(static_cast<size_t>(outFrames) * kChannels);
    }
    float* dst = feed.interleaved.data();
    for (int i = 0; i < outFrames; ++i) {
        dst[i * 2]     = left[i];
        dst[i * 2 + 1] = right[i];
    }
    const int dropped = fifo.push(dst, outFrames);
    if (dropped > 0) {
        droppedCounter += static_cast<std::uint64_t>(dropped);
        ++m_stats.dropEvents;
    }
}

int StreamOutputMixer::queuedFrames() const
{
    return std::max(m_rx.queued(), m_tx.queued());
}

int StreamOutputMixer::pull(float* out, int frames)
{
    if (!out || frames <= 0) {
        return 0;
    }
    std::fill(out, out + static_cast<size_t>(frames) * kChannels, 0.0f);
    if (!isPrepared()) {
        return 0;
    }

    const int rxTaken = m_rx.popAdd(out, frames);
    const int txTaken = m_tx.popAdd(out, frames);
    const int real = std::max(rxTaken, txTaken);
    m_stats.framesPulled += static_cast<std::uint64_t>(frames);
    m_stats.underrunFrames += static_cast<std::uint64_t>(frames - real);

    const int samples = real * kChannels;
    if (m_muted.load(std::memory_order_relaxed)) {
        // Consumed the FIFOs above so latency does not build while muted.
        std::fill(out, out + samples, 0.0f);
        return real;
    }
    const float gain = m_gainLinear.load(std::memory_order_relaxed);
    for (int i = 0; i < samples; ++i) {
        out[i] = std::clamp(out[i] * gain, -1.0f, 1.0f);
    }
    return real;
}

} // namespace AetherSDR
