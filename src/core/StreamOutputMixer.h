#pragma once

#include <QByteArray>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace AetherSDR {

class Resampler;

// Pure DSP mixer behind the "Stream Out" feature: the processed receive audio
// (interleaved float32 stereo at the RX output-device rate) and the processed
// transmit audio (interleaved int16 stereo at the 24 kHz transport rate) are
// each resampled to one target rate, held in their own bounded FIFOs, and
// summed on pull() with a gain, a mute and a hard clamp. The device side
// (StreamOutputSink) pulls whatever its QAudioSink has room for.
//
// Two FIFOs, summed at pull time, rather than one FIFO summed at push time:
// the two feeds arrive on independent cadences (10 ms RX drain, mic-capture
// TX blocks) and the backend already silences RX while keyed, so summing at
// the output edge keeps each feed's timing independent and gives the tests a
// deterministic result.
//
// Threading: NOT thread-safe. push*() and pull() run on the audio worker
// thread (the sink's pump timer lives there too). gain/mute are atomics so a
// GUI-side write cannot tear a read on the audio thread.
//
// Allocation: prepare() sizes every buffer for the largest block it expects;
// the hot path only reallocates if a block larger than maxInputFrames or a
// source rate different from the one prepared arrives (both counted so the
// diagnostics show it happened — a device-rate change is the only expected
// cause).
class StreamOutputMixer {
public:
    struct Stats {
        std::uint64_t rxFramesIn{0};       // frames accepted by pushRx (source rate)
        std::uint64_t txFramesIn{0};       // frames accepted by pushTx (source rate)
        std::uint64_t framesPulled{0};     // frames handed out by pull()
        std::uint64_t rxDroppedFrames{0};  // oldest RX frames discarded above the cap
        std::uint64_t txDroppedFrames{0};  // oldest TX frames discarded above the cap
        std::uint64_t dropEvents{0};       // how many pushes had to discard
        std::uint64_t underrunFrames{0};   // pull() frames filled with silence
        std::uint64_t resamplerRebuilds{0};// source-rate changes after prepare()
        std::uint64_t oversizeBlocks{0};   // pushes larger than maxInputFrames
    };

    static constexpr int kDefaultFifoMs = 250;
    static constexpr int kDefaultMaxInputFrames = 16384;

    StreamOutputMixer();
    ~StreamOutputMixer();

    // Size the FIFOs and build the RX/TX resamplers for the given source rates.
    // Call once from the owning thread before the first push; calling again
    // re-prepares (drops queued audio).
    void prepare(int targetRateHz,
                 int rxSourceRateHz = 48000,
                 int txSourceRateHz = 24000,
                 int fifoMs = kDefaultFifoMs,
                 int maxInputFrames = kDefaultMaxInputFrames);

    // Drop queued audio and restart resampler streaming state; keeps prepare()
    // sizing. Not for the hot path (Resampler::reset prewarms).
    void reset();

    bool isPrepared() const { return m_targetRate > 0; }
    int  targetRateHz() const { return m_targetRate; }

    void  setGainDb(float db);
    float gainDb() const { return m_gainDb.load(std::memory_order_relaxed); }
    void  setMuted(bool muted) { m_muted.store(muted, std::memory_order_relaxed); }
    bool  isMuted() const { return m_muted.load(std::memory_order_relaxed); }

    void pushRx(const float* interleavedStereo, int frames, int rateHz);
    void pushTx(const std::int16_t* interleavedStereo, int frames, int rateHz);

    // Fill `out` (interleaved stereo, `frames` frames) with RX+TX. Returns the
    // number of frames that carried real audio from at least one FIFO; the
    // remainder is silence and counted as underrun.
    int pull(float* out, int frames);

    // Frames the next pull() could serve without touching silence.
    int queuedFrames() const;
    int rxQueuedFrames() const { return m_rx.queued(); }
    int txQueuedFrames() const { return m_tx.queued(); }
    int fifoCapacityFrames() const { return m_rx.capacity(); }

    Stats stats() const { return m_stats; }
    void  resetStats() { m_stats = Stats{}; }

private:
    // Interleaved-stereo ring buffer with drop-oldest overflow.
    struct Fifo {
        std::vector<float> data;   // capacityFrames * 2
        int capacityFrames{0};
        int readFrame{0};
        int count{0};

        void  resize(int frames);
        void  clear() { readFrame = 0; count = 0; }
        int   capacity() const { return capacityFrames; }
        int   queued() const { return count; }
        // Returns the number of oldest frames discarded to make room.
        int   push(const float* interleaved, int frames);
        // Adds up to `frames` frames into `out` (accumulating), returns count.
        int   popAdd(float* out, int frames);
    };

    // One source feed: deinterleave scratch, per-channel resamplers, output.
    struct Feed {
        int sourceRate{0};
        std::unique_ptr<Resampler> left;
        std::unique_ptr<Resampler> right;
        std::vector<float> leftIn;
        std::vector<float> rightIn;
        QByteArray leftOut;
        QByteArray rightOut;
        std::vector<float> interleaved;
    };

    void  buildFeed(Feed& feed, int sourceRate);
    // Resample a deinterleaved block already sitting in feed.leftIn/rightIn
    // and push the result into `fifo`.
    void  resampleAndQueue(Feed& feed, int frames, Fifo& fifo,
                           std::uint64_t& droppedCounter);

    int   m_targetRate{0};
    int   m_maxInputFrames{kDefaultMaxInputFrames};
    int   m_fifoMs{kDefaultFifoMs};
    Feed  m_rxFeed;
    Feed  m_txFeed;
    Fifo  m_rx;
    Fifo  m_tx;
    std::atomic<float> m_gainDb{0.0f};
    std::atomic<float> m_gainLinear{1.0f};
    std::atomic<bool>  m_muted{false};
    Stats m_stats;
};

} // namespace AetherSDR
