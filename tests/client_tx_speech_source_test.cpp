// ClientTxSpeechSource: the head-of-chain speech player for Send Assist.
// Target: client_tx_speech_source_test. Run: build/client_tx_speech_source_test
//
// Pins the hand-off rules that have state and can drift: disabled means the
// mic passes through untouched; enabled and idle means silence, not mic;
// clips play in order with edge fades and both channels equal; a flush
// drops everything and fades out; sequence numbers are reported as clips
// finish; the ring refuses the 65th clip.

#include "core/ClientTxSpeechSource.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using AetherSDR::ClientTxSpeechSource;

static int g_failed = 0;
static void report(const char* name, bool ok, const char* detail = "")
{
    std::printf("[%s] %s %s\n", ok ? " OK " : "FAIL", name, detail);
    if (!ok) {
        ++g_failed;
    }
}

static std::unique_ptr<ClientTxSpeechSource::Clip> clipOf(size_t frames, float value, uint32_t seq)
{
    auto c = std::make_unique<ClientTxSpeechSource::Clip>();
    c->mono.assign(frames, value);
    c->sequence = seq;
    return c;
}

static std::vector<float> stereo(int frames, float fill)
{
    return std::vector<float>(static_cast<size_t>(frames) * 2, fill);
}

int main()
{
    ClientTxSpeechSource src;
    src.prepare(48000.0);

    // Disabled: process() leaves the mic buffer alone.
    {
        auto buf = stereo(64, 0.25f);
        src.process(buf.data(), 64, 2);
        bool untouched = true;
        for (float f : buf) {
            untouched = untouched && f == 0.25f;
        }
        report("disabled passes mic through", untouched);
    }

    // Enabled and idle: silence replaces the mic.
    src.setEnabled(true);
    {
        auto buf = stereo(64, 0.25f);
        src.process(buf.data(), 64, 2);
        bool silent = true;
        for (float f : buf) {
            silent = silent && f == 0.0f;
        }
        report("enabled idle is silence", silent);
        report("idle reports not playing", !src.isPlaying());
    }

    // Two clips play in order; both channels carry the same sample; the
    // 5 ms edges fade so the first sample is below full and the middle is
    // at full level (gain 0 dB).
    src.setLevelDb(0.0f);
    report("enqueue first", src.enqueue(clipOf(1000, 0.5f, 7)));
    report("enqueue second", src.enqueue(clipOf(1000, -0.5f, 8)));
    report("two queued", src.queuedClips() == 2);
    {
        auto buf = stereo(500, 0.0f);
        src.process(buf.data(), 500, 2);
        report("first sample faded in", buf[0] > 0.0f && buf[0] < 0.5f);
        report("middle at level", std::fabs(buf[2 * 400] - 0.5f) < 1e-6f);
        report("both channels equal", buf[2 * 400] == buf[2 * 400 + 1]);
        report("playing while a clip is active", src.isPlaying());
        report("one still queued", src.queuedClips() == 1);
    }
    {
        auto buf = stereo(600, 0.0f);
        src.process(buf.data(), 600, 2);   // finishes clip 7 (500 more), starts 8
        report("finished sequence reported", src.lastFinishedSequence() == 7);
        report("second clip audible", buf[2 * 599] < 0.0f);
    }
    {
        auto buf = stereo(2000, 0.0f);
        src.process(buf.data(), 2000, 2);  // drains clip 8 and goes idle
        report("second finished", src.lastFinishedSequence() == 8);
        report("idle after drain", !src.isPlaying() && src.queuedClips() == 0);
        report("frames counted", src.framesRendered() == 2000);
    }

    // Flush: everything queued goes, output fades from the last sample to 0.
    report("enqueue for flush", src.enqueue(clipOf(48000, 0.8f, 9)));
    {
        auto buf = stereo(1000, 0.0f);
        src.process(buf.data(), 1000, 2);
        src.flush();
        auto out = stereo(1000, 0.7f);
        src.process(out.data(), 1000, 2);
        report("flush ends silent", out[2 * 999] == 0.0f);
        report("flush drops queue", src.queuedClips() == 0 && !src.isPlaying());
        report("flush reports the interrupted clip", src.lastFinishedSequence() == 9);
    }

    // Ring capacity: 64 slots, the 65th is refused (and freed).
    {
        int accepted = 0;
        for (int i = 0; i < 70; ++i) {
            if (src.enqueue(clipOf(10, 0.1f, 100 + i))) {
                ++accepted;
            }
        }
        report("ring holds exactly 64", accepted == ClientTxSpeechSource::kQueueSlots);
        src.reset();
        report("reset clears the ring", src.queuedClips() == 0);
    }

    // Level: -20 dB scales the plateau.
    src.setLevelDb(-20.0f);
    report("enqueue for level", src.enqueue(clipOf(2000, 1.0f, 200)));
    {
        auto buf = stereo(1000, 0.0f);
        src.process(buf.data(), 1000, 2);
        report("level applied", std::fabs(buf[2 * 800] - 0.1f) < 1e-3f);
    }

    // Disable mid-clip: the clip is dropped and the mic passes again.
    src.setEnabled(false);
    {
        auto buf = stereo(100, 0.3f);
        src.process(buf.data(), 100, 2);
        report("disable mid-clip passes mic", buf[0] == 0.3f);
        report("disable reports the dropped clip", src.lastFinishedSequence() == 200);
    }

    // A new over can arrive before the audio thread observes Stop.
    src.reset();
    src.setEnabled(true);
    src.setLevelDb(0.0f);
    src.enqueue(clipOf(1000, -0.5f, 300));
    src.flush();
    src.enqueue(clipOf(1000, 0.5f, 301));
    {
        auto buf = stereo(500, 0.0f);
        src.process(buf.data(), 500, 2);
        src.process(buf.data(), 500, 2);
        report("Stop preserves clips enqueued for the next over", buf[800] > 0.4f);
    }
    src.flush();
    src.reset();
    src.enqueue(clipOf(1000, 0.5f, 302));
    {
        auto buf = stereo(500, 0.0f);
        src.process(buf.data(), 500, 2);
        report("reset acknowledges pending Stop", buf[800] > 0.4f);
    }
    src.reset();

    // Streaming transport boundaries must not fade or insert silence.
    src.setEnabled(true);
    src.setLevelDb(0.0f);
    {
        for (int i = 0; i < 2; ++i) {
            auto clip = std::make_unique<ClientTxSpeechSource::Clip>();
            clip->mono.assign(100, 0.25f);
            clip->fadeEdges = false;
            src.enqueue(std::move(clip));
        }
        std::vector<float> samples(200, 0.0f);
        src.process(samples.data(), 200, 1);
        bool continuous = true;
        for (float sample : samples) {
            continuous = continuous && sample == 0.25f;
        }
        report("stream boundaries preserve every PCM sample", continuous);
    }
    src.reset();

    // Mono channel layout and bad arguments never crash.
    src.setEnabled(true);
    {
        std::vector<float> mono(64, 0.0f);
        src.process(mono.data(), 64, 1);
        src.process(nullptr, 64, 2);
        src.process(mono.data(), 0, 2);
        src.process(mono.data(), 64, 3);
        report("odd arguments tolerated", true);
    }

    if (g_failed == 0) {
        std::printf("client_tx_speech_source_test: all passed\n");
    }
    return g_failed == 0 ? 0 : 1;
}
