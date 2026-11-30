// tx_monitor_tap_test — the host-side MON tap: 192 kHz TXA IQ in, 24 kHz
// mono audio out. Decimator response, the three demodulators, the DC
// blocker, the gain/enable knobs and the block cadence to the handler.

#include "core/dsp/TxMonitorTap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <span>
#include <vector>

using AetherSDR::dsp::TxMonitorTap;

namespace {

int g_failed = 0;

void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) ++g_failed;
}

// Magnitude of a real tone in a 24 kHz mono record, by projection.
double toneMagnitude(std::span<const float> audio, double frequencyHz, int rateHz)
{
    double re = 0.0;
    double im = 0.0;
    for (std::size_t n = 0; n < audio.size(); ++n) {
        const double phase = 2.0 * std::numbers::pi * frequencyHz
            * static_cast<double>(n) / rateHz;
        re += audio[n] * std::cos(phase);
        im += audio[n] * std::sin(phase);
    }
    // A real tone of amplitude A projects to A/2 in each of ±f.
    return 2.0 * std::hypot(re, im) / static_cast<double>(audio.size());
}

struct Capture {
    std::vector<float> audio;
    std::size_t emits = 0;
    std::size_t lastBlock = 0;
};

Capture run(TxMonitorTap& tap, std::span<const float> i, std::span<const float> q,
            std::size_t block = 256)
{
    Capture capture;
    tap.setHandler([&capture](std::span<const float> mono) {
        capture.audio.insert(capture.audio.end(), mono.begin(), mono.end());
        ++capture.emits;
        capture.lastBlock = mono.size();
    });
    for (std::size_t offset = 0; offset < i.size(); offset += block) {
        const std::size_t n = std::min(block, i.size() - offset);
        tap.push(i.subspan(offset, n), q.subspan(offset, n));
    }
    return capture;
}

// Real tone in both lanes (the WDSP TXA convention for a real signal), or
// an analytic USB tone (I = cos, Q = sin), or an FM carrier.
std::vector<float> realTone(double hz, double amplitude, std::size_t samples,
                            double dc = 0.0)
{
    std::vector<float> out(samples);
    for (std::size_t n = 0; n < samples; ++n) {
        out[n] = static_cast<float>(dc + amplitude * std::cos(
            2.0 * std::numbers::pi * hz * static_cast<double>(n) / TxMonitorTap::kInputRateHz));
    }
    return out;
}

void checkCoefficients()
{
    const std::span<const float> h = TxMonitorTap::coefficients();
    check(h.size() == TxMonitorTap::kTaps, "decimator has kTaps coefficients");
    double sum = 0.0;
    for (const float tap : h) sum += tap;
    check(std::abs(sum - 1.0) < 1.0e-5, "decimator is unity gain at DC");
    bool symmetric = true;
    for (std::size_t k = 0; k < h.size() / 2; ++k) {
        symmetric = symmetric && std::abs(h[k] - h[h.size() - 1 - k]) < 1.0e-7F;
    }
    check(symmetric, "decimator is linear phase (symmetric taps)");
}

void checkRealLanePassband()
{
    TxMonitorTap tap;
    tap.setDemod(TxMonitorTap::Demod::RealLane);
    tap.setEnabled(true);
    constexpr std::size_t samples = 192'000;   // 1 s
    const std::vector<float> i = realTone(1'000.0, 0.5, samples);
    const Capture out = run(tap, i, i);
    check(out.audio.size() == samples / TxMonitorTap::kDecimation,
          "8:1 decimation yields 24 000 samples for 192 000 in");
    check(out.lastBlock == TxMonitorTap::kEmitSamples,
          "handler receives kEmitSamples (240) per block");
    check(out.emits == out.audio.size() / TxMonitorTap::kEmitSamples,
          "every emitted block is exactly one kEmitSamples chunk");
    // Skip the first 20 ms: filter and DC-blocker settling.
    const std::span<const float> settled(out.audio.data() + 480, out.audio.size() - 480);
    const double mag = toneMagnitude(settled, 1'000.0, TxMonitorTap::kOutputRateHz);
    check(std::abs(mag - 0.5) < 0.05, "1 kHz passes at unity (±10 %)");
}

void checkStopband()
{
    TxMonitorTap tap;
    tap.setDemod(TxMonitorTap::Demod::RealLane);
    tap.setEnabled(true);
    constexpr std::size_t samples = 192'000;
    // 22 kHz at 192 kHz folds to 2 kHz after 8:1 decimation (24 - 22).
    const std::vector<float> i = realTone(22'000.0, 0.5, samples);
    const Capture out = run(tap, i, i);
    const std::span<const float> settled(out.audio.data() + 480, out.audio.size() - 480);
    const double alias = toneMagnitude(settled, 2'000.0, TxMonitorTap::kOutputRateHz);
    check(alias < 0.5 * std::pow(10.0, -40.0 / 20.0),
          "22 kHz alias into the audio band is below -40 dB");
}

void checkGainAndEnable()
{
    TxMonitorTap tap;
    tap.setDemod(TxMonitorTap::Demod::RealLane);
    constexpr std::size_t samples = 96'000;
    const std::vector<float> i = realTone(1'000.0, 0.5, samples);
    {
        const Capture out = run(tap, i, i);
        check(out.emits == 0 && out.audio.empty(), "disabled tap produces nothing");
    }
    tap.setEnabled(true);
    tap.setGain(0.5F);
    {
        const Capture out = run(tap, i, i);
        const std::span<const float> settled(out.audio.data() + 480, out.audio.size() - 480);
        const double mag = toneMagnitude(settled, 1'000.0, TxMonitorTap::kOutputRateHz);
        check(std::abs(mag - 0.25) < 0.03, "gain 0.5 halves the monitor level");
    }
    tap.setGain(-3.0F);
    check(tap.gain() == 0.0F, "negative gain clamps to silence");
    tap.setGain(1.0F);
    tap.setEnabled(false);
    tap.setEnabled(true);
    {
        // Re-enable must not carry the previous run's DC-blocker/decimator
        // history: the first block after a fresh enable is fully formed.
        const Capture out = run(tap, i, i);
        check(out.lastBlock == TxMonitorTap::kEmitSamples,
              "re-enable resets state and still emits whole blocks");
    }
}

void checkEnvelopeRemovesCarrier()
{
    TxMonitorTap tap;
    tap.setDemod(TxMonitorTap::Demod::Envelope);
    tap.setEnabled(true);
    constexpr std::size_t samples = 192'000;
    // AM as WDSP makes it: both lanes carry carrier + audio, carrier 0.5,
    // 1 kHz modulation 0.25 (50 %).
    const std::vector<float> i = realTone(1'000.0, 0.25, samples, 0.5);
    const Capture out = run(tap, i, i);
    const std::span<const float> settled(out.audio.data() + 2'400, out.audio.size() - 2'400);
    double mean = 0.0;
    for (const float s : settled) mean += s;
    mean /= static_cast<double>(settled.size());
    check(std::abs(mean) < 0.01, "AM envelope: the carrier's DC is blocked");
    const double mag = toneMagnitude(settled, 1'000.0, TxMonitorTap::kOutputRateHz);
    // |I + jQ| with I = Q = c + m is √2·(c + m): the modulation comes out
    // at √2 · 0.25.
    check(std::abs(mag - std::numbers::sqrt2 * 0.25) < 0.05,
          "AM envelope: the modulation is recovered");
}

void checkFmRecoversTone()
{
    TxMonitorTap tap;
    tap.setDemod(TxMonitorTap::Demod::Fm);
    tap.setFmDeviationHz(5'000.0);
    tap.setEnabled(true);
    constexpr std::size_t samples = 192'000;
    std::vector<float> i(samples);
    std::vector<float> q(samples);
    // Carrier at baseband, 1 kHz tone at full (5 kHz) deviation.
    double phase = 0.0;
    for (std::size_t n = 0; n < samples; ++n) {
        const double audio = std::cos(2.0 * std::numbers::pi * 1'000.0
            * static_cast<double>(n) / TxMonitorTap::kInputRateHz);
        phase += 2.0 * std::numbers::pi * 5'000.0 * audio / TxMonitorTap::kInputRateHz;
        i[n] = static_cast<float>(0.8 * std::cos(phase));
        q[n] = static_cast<float>(0.8 * std::sin(phase));
    }
    const Capture out = run(tap, i, q);
    const std::span<const float> settled(out.audio.data() + 480, out.audio.size() - 480);
    const double mag = toneMagnitude(settled, 1'000.0, TxMonitorTap::kOutputRateHz);
    check(std::abs(mag - 1.0) < 0.1, "NFM: full deviation demodulates to full scale");
    double peak = 0.0;
    for (const float s : settled) peak = std::max(peak, static_cast<double>(std::abs(s)));
    check(peak <= 1.0, "NFM: output is clamped to ±1.0");
}

void checkStereoFrame()
{
    const std::vector<float> mono{0.25F, -0.5F, 1.0F};
    const QByteArray frame = AetherSDR::dsp::txMonitorStereoFrame(mono);
    check(frame.size() == static_cast<qsizetype>(mono.size() * 2 * sizeof(float)),
          "stereo frame is interleaved float32 L/R");
    const auto* f = reinterpret_cast<const float*>(frame.constData());
    check(f[0] == 0.25F && f[1] == 0.25F && f[2] == -0.5F && f[3] == -0.5F
              && f[4] == 1.0F && f[5] == 1.0F,
          "stereo frame duplicates the mono sample into both channels");
}

} // namespace

int main()
{
    checkCoefficients();
    checkRealLanePassband();
    checkStopband();
    checkGainAndEnable();
    checkEnvelopeRemovesCarrier();
    checkFmRecoversTone();
    checkStereoFrame();
    if (g_failed != 0) {
        std::cerr << g_failed << " check(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "TX monitor tap tests passed\n";
    return EXIT_SUCCESS;
}
