// Standalone test harness for StreamOutputMixer (the "Stream Out" DSP core).
// Build: produced by CMake as `stream_output_mixer_test`.
// Exit code 0 on all pass, 1 on any failure.
//
// Covers: 44.1 kHz RX -> 48 kHz pull keeps tone frequency and level; 24 kHz
// int16 TX sums with RX; gain in dB; mute; drop-oldest FIFO with counters;
// empty pull is silence without underflow; no heap allocation after prepare.

#include "core/StreamOutputMixer.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

using AetherSDR::StreamOutputMixer;

// ─── Allocation counter ──────────────────────────────────────────────────────
// Counts every global operator new so the steady-state test can prove the
// hot path (push + pull) never touches the heap once prepare() has run.

namespace {
std::atomic<std::uint64_t> g_allocations{0};
}

void* operator new(std::size_t size)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) {
        return p;
    }
    throw std::bad_alloc();
}
void* operator new[](std::size_t size)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) {
        return p;
    }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

constexpr double kTwoPi = 6.283185307179586476;
int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-52s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

// Continuous-phase stereo tone source so block boundaries never click.
struct ToneSource {
    double rate;
    double freq;
    float amplitude;
    double phase{0.0};

    void fill(std::vector<float>& stereo, int frames)
    {
        stereo.resize(static_cast<size_t>(frames) * 2);
        for (int i = 0; i < frames; ++i) {
            const float s = amplitude * static_cast<float>(std::sin(phase));
            stereo[static_cast<size_t>(i) * 2] = s;
            stereo[static_cast<size_t>(i) * 2 + 1] = s;
            phase += kTwoPi * freq / rate;
            if (phase > kTwoPi) {
                phase -= kTwoPi;
            }
        }
    }
    void fillInt16(std::vector<std::int16_t>& stereo, int frames)
    {
        stereo.resize(static_cast<size_t>(frames) * 2);
        for (int i = 0; i < frames; ++i) {
            const float s = amplitude * static_cast<float>(std::sin(phase));
            const auto v = static_cast<std::int16_t>(std::lround(s * 32767.0f));
            stereo[static_cast<size_t>(i) * 2] = v;
            stereo[static_cast<size_t>(i) * 2 + 1] = v;
            phase += kTwoPi * freq / rate;
            if (phase > kTwoPi) {
                phase -= kTwoPi;
            }
        }
    }
};

float rmsLeft(const std::vector<float>& stereo, size_t fromFrame)
{
    double sumSq = 0.0;
    size_t n = 0;
    for (size_t f = fromFrame; f * 2 < stereo.size(); ++f) {
        const double v = stereo[f * 2];
        sumSq += v * v;
        ++n;
    }
    return n ? static_cast<float>(std::sqrt(sumSq / static_cast<double>(n))) : 0.0f;
}

float peakAbs(const std::vector<float>& stereo)
{
    float peak = 0.0f;
    for (float v : stereo) {
        peak = std::max(peak, std::fabs(v));
    }
    return peak;
}

// Zero-crossing frequency estimate on the left channel.
double estimateFrequency(const std::vector<float>& stereo, size_t fromFrame, double rate)
{
    size_t crossings = 0;
    size_t frames = 0;
    float prev = stereo[fromFrame * 2];
    for (size_t f = fromFrame + 1; f * 2 < stereo.size(); ++f) {
        const float v = stereo[f * 2];
        if ((prev < 0.0f && v >= 0.0f) || (prev >= 0.0f && v < 0.0f)) {
            ++crossings;
        }
        prev = v;
        ++frames;
    }
    return frames ? (static_cast<double>(crossings) / 2.0) * rate / static_cast<double>(frames) : 0.0;
}

// Goertzel amplitude of a tone at `freq` in the left channel over an exact
// number of cycles (N frames must hold an integer number of periods).
double toneAmplitude(const std::vector<float>& stereo, size_t fromFrame, size_t n,
                     double freq, double rate)
{
    const double w = kTwoPi * freq / rate;
    const double coeff = 2.0 * std::cos(w);
    double s0 = 0.0;
    double s1 = 0.0;
    double s2 = 0.0;
    for (size_t i = 0; i < n; ++i) {
        s0 = stereo[(fromFrame + i) * 2] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double re = s1 - s2 * std::cos(w);
    const double im = s2 * std::sin(w);
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(n);
}

// Drives the mixer like the sink does: push one RX block (and optionally one
// TX block) per 10 ms, then pull whatever is queued into `out`.
struct Driver {
    StreamOutputMixer& mixer;
    std::vector<float> rxBlock;
    std::vector<std::int16_t> txBlock;
    std::vector<float> pullBuf;

    explicit Driver(StreamOutputMixer& m) : mixer(m)
    {
        pullBuf.resize(static_cast<size_t>(mixer.fifoCapacityFrames()) * 2 + 16);
    }

    void step(ToneSource* rx, int rxFrames, int rxRate,
              ToneSource* tx, int txFrames, int txRate,
              std::vector<float>* out)
    {
        if (rx) {
            rx->fill(rxBlock, rxFrames);
            mixer.pushRx(rxBlock.data(), rxFrames, rxRate);
        }
        if (tx) {
            tx->fillInt16(txBlock, txFrames);
            mixer.pushTx(txBlock.data(), txFrames, txRate);
        }
        const int queued = mixer.queuedFrames();
        if (queued <= 0) {
            return;
        }
        mixer.pull(pullBuf.data(), queued);
        if (out) {
            out->insert(out->end(), pullBuf.begin(),
                        pullBuf.begin() + static_cast<std::ptrdiff_t>(queued) * 2);
        }
    }
};

void testRx44100To48000Tone()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 44100, 24000);
    Driver drv(mixer);
    ToneSource rx{44100.0, 1000.0, 0.5f};
    std::vector<float> out;
    for (int i = 0; i < 100; ++i) {           // 1 s of 10 ms blocks
        drv.step(&rx, 441, 44100, nullptr, 0, 0, &out);
    }
    const size_t frames = out.size() / 2;
    const bool enoughOut = frames > 40000 && frames <= 48000;
    report("44.1k RX -> 48k pull produces ~1 s of audio", enoughOut,
           "frames=" + std::to_string(frames));
    if (!enoughOut) {
        return;
    }
    const size_t skip = 4800;                  // skip the SRC settle
    const double f = estimateFrequency(out, skip, 48000.0);
    report("44.1k RX -> 48k pull keeps the tone at 1 kHz",
           std::fabs(f - 1000.0) < 20.0, "f=" + std::to_string(f));
    const float rms = rmsLeft(out, skip);
    const float expected = 0.5f / std::sqrt(2.0f);
    report("44.1k RX -> 48k pull keeps the level",
           std::fabs(rms - expected) < expected * 0.05f,
           "rms=" + std::to_string(rms) + " expected=" + std::to_string(expected));
}

void testTxSumsWithRx()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 48000, 24000);
    Driver drv(mixer);
    ToneSource rx{48000.0, 500.0, 0.25f};
    ToneSource tx{24000.0, 2000.0, 0.25f};
    std::vector<float> out;
    for (int i = 0; i < 100; ++i) {
        drv.step(&rx, 480, 48000, &tx, 240, 24000, &out);
    }
    const size_t frames = out.size() / 2;
    if (frames < 20000) {
        report("TX 24k int16 + RX sum: enough output", false,
               "frames=" + std::to_string(frames));
        return;
    }
    const size_t skip = 9600;                  // 200 ms: both SRC paths settled
    const size_t n = 4800;                     // 100 ms: 50 and 200 whole cycles
    const double rxAmp = toneAmplitude(out, skip, n, 500.0, 48000.0);
    const double txAmp = toneAmplitude(out, skip, n, 2000.0, 48000.0);
    report("TX 24k int16 sums with RX: RX tone present at level",
           std::fabs(rxAmp - 0.25) < 0.02, "amp=" + std::to_string(rxAmp));
    report("TX 24k int16 sums with RX: TX tone present at level",
           std::fabs(txAmp - 0.25) < 0.02, "amp=" + std::to_string(txAmp));
    const StreamOutputMixer::Stats st = mixer.stats();
    report("TX 24k int16 sums with RX: no drops in steady state",
           st.dropEvents == 0 && st.rxDroppedFrames == 0 && st.txDroppedFrames == 0,
           "dropEvents=" + std::to_string(st.dropEvents));
}

void testGainDb()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 48000, 24000);
    Driver drv(mixer);
    ToneSource rx{48000.0, 1000.0, 0.5f};

    std::vector<float> unity;
    mixer.setGainDb(0.0f);
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 480, 48000, nullptr, 0, 0, &unity);
    }
    std::vector<float> minus6;
    mixer.setGainDb(-6.0f);
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 480, 48000, nullptr, 0, 0, &minus6);
    }
    const float ratio = rmsLeft(minus6, 0) / rmsLeft(unity, 0);
    const float expected = std::pow(10.0f, -6.0f / 20.0f);
    report("gain -6 dB scales the output by 0.501",
           std::fabs(ratio - expected) < 0.01f, "ratio=" + std::to_string(ratio));

    std::vector<float> hot;
    mixer.setGainDb(10.0f);
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 480, 48000, nullptr, 0, 0, &hot);
    }
    const float peak = peakAbs(hot);
    report("gain +10 dB on a 0.5 tone clamps at exactly 1.0",
           peak <= 1.0f && peak > 0.999f, "peak=" + std::to_string(peak));
}

void testMute()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 48000, 24000);
    Driver drv(mixer);
    ToneSource rx{48000.0, 1000.0, 0.5f};
    mixer.setMuted(true);
    std::vector<float> out;
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 480, 48000, nullptr, 0, 0, &out);
    }
    report("mute yields silence", !out.empty() && peakAbs(out) == 0.0f,
           "peak=" + std::to_string(peakAbs(out)));
    report("mute still drains the FIFO (no latency build-up)",
           mixer.queuedFrames() == 0, "queued=" + std::to_string(mixer.queuedFrames()));
    mixer.setMuted(false);
    out.clear();
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 480, 48000, nullptr, 0, 0, &out);
    }
    report("unmute restores audio", peakAbs(out) > 0.4f,
           "peak=" + std::to_string(peakAbs(out)));
}

void testFifoDropsOldest()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 48000, 24000, 250);
    const int cap = mixer.fifoCapacityFrames();
    report("FIFO capacity is 250 ms at 48 kHz", cap == 12000, "cap=" + std::to_string(cap));

    // A ramp encodes the frame index so the survivor can be identified.
    const int total = 24000;                   // 500 ms, twice the cap
    std::vector<float> ramp(static_cast<size_t>(total) * 2);
    for (int i = 0; i < total; ++i) {
        const float v = static_cast<float>(i) * 1e-6f;
        ramp[static_cast<size_t>(i) * 2] = v;
        ramp[static_cast<size_t>(i) * 2 + 1] = v;
    }
    for (int off = 0; off < total; off += 480) {
        mixer.pushRx(ramp.data() + static_cast<size_t>(off) * 2, 480, 48000);
    }
    const StreamOutputMixer::Stats st = mixer.stats();
    report("FIFO never exceeds the cap", mixer.queuedFrames() == cap,
           "queued=" + std::to_string(mixer.queuedFrames()));
    report("FIFO counts the dropped frames",
           st.rxDroppedFrames == static_cast<std::uint64_t>(total - cap) && st.dropEvents > 0,
           "dropped=" + std::to_string(st.rxDroppedFrames)
               + " events=" + std::to_string(st.dropEvents));

    std::vector<float> out(static_cast<size_t>(cap) * 2);
    const int got = mixer.pull(out.data(), cap);
    const float first = out[0];
    const float expectedFirst = static_cast<float>(total - cap) * 1e-6f;
    report("FIFO dropped the OLDEST frames (newest 250 ms survive)",
           got == cap && std::fabs(first - expectedFirst) < 1e-9f,
           "first=" + std::to_string(first) + " expected=" + std::to_string(expectedFirst));
    const float last = out[static_cast<size_t>(cap - 1) * 2];
    report("FIFO keeps order through the wrap",
           std::fabs(last - static_cast<float>(total - 1) * 1e-6f) < 1e-9f,
           "last=" + std::to_string(last));
}

void testEmptyPullIsSilence()
{
    StreamOutputMixer unprepared;
    std::vector<float> out(960, 1.0f);
    const int gotUnprepared = unprepared.pull(out.data(), 480);
    report("pull before prepare returns 0 and silence",
           gotUnprepared == 0 && peakAbs(out) == 0.0f);
    std::vector<float> junk(960, 0.5f);
    unprepared.pushRx(junk.data(), 480, 48000);   // must be a harmless no-op
    report("push before prepare is ignored", unprepared.queuedFrames() == 0);

    StreamOutputMixer mixer;
    mixer.prepare(48000, 48000, 24000);
    std::fill(out.begin(), out.end(), 1.0f);
    const int got = mixer.pull(out.data(), 480);
    const StreamOutputMixer::Stats st = mixer.stats();
    report("pull on an empty FIFO returns 0 and silence",
           got == 0 && peakAbs(out) == 0.0f);
    report("empty pull is counted as underrun", st.underrunFrames == 480,
           "underrun=" + std::to_string(st.underrunFrames));
    report("pull with null/zero arguments is safe",
           mixer.pull(nullptr, 480) == 0 && mixer.pull(out.data(), 0) == 0);
}

void testSteadyStateNoAllocation()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 44100, 24000);
    Driver drv(mixer);
    ToneSource rx{44100.0, 700.0, 0.3f};
    ToneSource tx{24000.0, 1500.0, 0.3f};
    // Warm-up covers the driver's own vector growth and any first-call
    // lazy work inside the converters.
    for (int i = 0; i < 50; ++i) {
        drv.step(&rx, 441, 44100, &tx, 240, 24000, nullptr);
    }
    const std::uint64_t before = g_allocations.load();
    int maxQueued = 0;
    for (int i = 0; i < 1000; ++i) {           // 10 s of real-time blocks
        drv.step(&rx, 441, 44100, &tx, 240, 24000, nullptr);
        maxQueued = std::max(maxQueued, mixer.queuedFrames());
    }
    const std::uint64_t allocations = g_allocations.load() - before;
    report("no heap allocation across 1000 push/pull blocks", allocations == 0,
           "allocations=" + std::to_string(allocations));
    const StreamOutputMixer::Stats st = mixer.stats();
    report("steady state: FIFO stays shallow and never drops",
           maxQueued < 2000 && st.dropEvents == 0 && st.oversizeBlocks == 0
               && st.resamplerRebuilds == 0,
           "maxQueued=" + std::to_string(maxQueued)
               + " drops=" + std::to_string(st.dropEvents));
    report("steady state: every pushed RX frame was accounted for",
           st.rxFramesIn == static_cast<std::uint64_t>(1050) * 441,
           "rxFramesIn=" + std::to_string(st.rxFramesIn));
}

void testRateChangeRebuildsOnce()
{
    StreamOutputMixer mixer;
    mixer.prepare(48000, 44100, 24000);
    std::vector<float> block(960, 0.1f);
    mixer.pushRx(block.data(), 480, 48000);       // device rate changed
    mixer.pushRx(block.data(), 480, 48000);
    const StreamOutputMixer::Stats st = mixer.stats();
    report("RX source-rate change rebuilds the converter exactly once",
           st.resamplerRebuilds == 1, "rebuilds=" + std::to_string(st.resamplerRebuilds));
    report("RX at the target rate passes through 1:1",
           mixer.queuedFrames() == 960, "queued=" + std::to_string(mixer.queuedFrames()));
}

} // namespace

int main()
{
    std::printf("StreamOutputMixer test harness\n\n");

    testRx44100To48000Tone();
    testTxSumsWithRx();
    testGainDb();
    testMute();
    testFifoDropsOldest();
    testEmptyPullIsSilence();
    testSteadyStateNoAllocation();
    testRateChangeRebuildsOnce();

    std::printf("\n%s\n",
                g_failed == 0
                    ? "All tests passed."
                    : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
