#pragma once

#include <algorithm>

namespace AetherSDR {

// Operator-tunable device timing for the Stream Out / Stream In virtual-cable
// endpoints (Radio Setup -> Audio), the same three knobs Thetis exposes for
// VAC: sample rate, device buffer, ring buffer.
//
//  rateHz    0 = Auto (48 kHz preferred, then what the device accepts);
//            otherwise that rate is tried first. If the device refuses it the
//            ladder falls back and the diagnostics report the fallback.
//  bufferMs  the Windows/Qt device buffer (QAudioSink/QAudioSource size).
//  ringMs    Stream Out: capacity of the mix FIFO, i.e. the most latency the
//            stream may build up before the oldest audio is dropped.
//            Stream In: prefill. At the start of each modem transmission
//            this much audio is gathered before any of it is released, so the
//            radio's TX queue starts with a cushion and capture-timer jitter
//            cannot open gaps in the modem's signal. 0 = pass straight through.
struct StreamTiming {
    int rateHz{0};
    int bufferMs{60};
    int ringMs{0};

    static constexpr int kMinBufferMs = 10;
    static constexpr int kMaxBufferMs = 200;
    static constexpr int kOutMinRingMs = 50;
    static constexpr int kOutMaxRingMs = 1000;
    static constexpr int kOutDefaultRingMs = 250;
    static constexpr int kInMinRingMs = 0;
    // Must stay below the shallowest backend TX queue (SunSDR: 32 x 5.12 ms
    // ~= 164 ms), or the prefill burst would overflow it on release.
    static constexpr int kInMaxRingMs = 150;
    static constexpr int kInDefaultRingMs = 60;

    static int clampRate(int hz)
    {
        switch (hz) {
        case 44100: case 48000: case 96000: return hz;
        default: return 0;
        }
    }
    static StreamTiming forOutput(int rateHz, int bufferMs, int ringMs)
    {
        return {clampRate(rateHz), std::clamp(bufferMs, kMinBufferMs, kMaxBufferMs),
                std::clamp(ringMs, kOutMinRingMs, kOutMaxRingMs)};
    }
    static StreamTiming forInput(int rateHz, int bufferMs, int ringMs)
    {
        return {clampRate(rateHz), std::clamp(bufferMs, kMinBufferMs, kMaxBufferMs),
                std::clamp(ringMs, kInMinRingMs, kInMaxRingMs)};
    }
};

} // namespace AetherSDR
