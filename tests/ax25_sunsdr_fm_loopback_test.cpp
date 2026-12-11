// AX.25 1200 baud through the SunSDR NFM transmit chain, demodulated and
// decoded again. Answers one question offline, without keying a radio: does a
// packet the modem builds survive the TX DSP it actually goes through on a
// SunSDR (panel gain, leveler, speech processor, pre-emphasis, ALC, FM
// modulator) well enough for an ordinary FM receiver + TNC to decode it?
//
// Path mirrored from the app:
//   ax25BuildTransmitAudio (24 kHz stereo float)
//   -> int16 (AudioEngine::feedDaxTxAudioInternal, host-modulated arm)
//   -> mono, 24 k -> 48 k (SunSdrBackend::submitTxAudio)
//   -> SunSdrTxDsp::processMicrophone (WDSP TXA, NFM)   -> IQ at 39062.5 Hz
//   -> FM discriminator, optional de-emphasis, -> 24 kHz
//   -> AetherAx25LibmodemShim::processMonoFloat

#include "core/Resampler.h"
#include "core/backends/sunsdr/SunSdrTxDsp.h"
#include "core/backends/sunsdr/SunSdrTxStream.h"
#include "core/tnc/AetherAx25LibmodemShim.h"

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::sunsdr;

namespace {

double micGainFromSlider(int level)   // SunSdrBackend.cpp txMicGain()
{
    const int c = std::clamp(level, 0, 100);
    return c == 0 ? 0.0 : std::pow(10.0, (c - 50.0) * 0.4 / 20.0);
}

struct Result {
    bool ok{false};
    double peakDevHz{0.0};
    double p99DevHz{0.0};
    int decodedFlat{0};
    int decodedDeemph{0};
    double delayStartMs{0.0};
    double delayEndMs{0.0};
    long lastActiveIq{-1};
    std::vector<std::pair<int, int>> cutDecodes;   // (ms cut before end, frames)
};

int decode(const std::vector<float>& audio24k)
{
    AetherAx25LibmodemShim shim;
    shim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));
    // Feed in 20 ms chunks, as the RX tap does.
    int frames = 0;
    const int chunk = 480;
    for (std::size_t i = 0; i < audio24k.size(); i += chunk) {
        const int n = static_cast<int>(std::min<std::size_t>(chunk, audio24k.size() - i));
        frames += shim.processMonoFloat(audio24k.data() + i, n, 24000).size();
    }
    return frames;
}

// Silence after the frame: 24 kHz modem side, 48 kHz after upsampling. The
// defaults flush the TX DSP; 0/0 reproduces the app before kTxDspFlushMs.
int gPad24 = 2400;
int gPad48 = 9600;

Result run(int micSlider, bool procOn, int procLevel, bool leveler)
{
    Result r;
    const Ax25DemodConfig cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    const Ax25TransmitResult tx = ax25BuildTransmitAudio(
        cfg, QStringLiteral("K0KOZ-7>APZATH,WIDE1-1,WIDE2-1::WXBOT    :FM19hb{1"),
        QStringLiteral("K0KOZ-7"));
    if (!tx.ok) {
        std::printf("packetize failed: %s\n", qPrintable(tx.error));
        return r;
    }

    // 24 kHz stereo float -> int16 -> mono float (both conversions as the app does).
    const auto* st = reinterpret_cast<const float*>(tx.stereoFloat32Pcm.constData());
    const int frames = tx.audioFrames;
    std::vector<float> mono24(static_cast<std::size_t>(frames) + gPad24, 0.0F); // + tail
    for (int i = 0; i < frames; ++i) {
        auto q = [](float v) {
            return static_cast<float>(static_cast<qint16>(
                std::clamp(v * 32768.0F, -32768.0F, 32767.0F))) / 32768.0F;
        };
        mono24[static_cast<std::size_t>(i)] = 0.5F * (q(st[i * 2]) + q(st[i * 2 + 1]));
    }
    Resampler up(24'000, 48'000, 8192);
    std::vector<float> mono48;
    for (std::size_t i = 0; i < mono24.size(); i += 4096) {
        const int n = static_cast<int>(std::min<std::size_t>(4096, mono24.size() - i));
        const QByteArray o = up.process(mono24.data() + i, n);
        const auto* f = reinterpret_cast<const float*>(o.constData());
        mono48.insert(mono48.end(), f, f + o.size() / static_cast<int>(sizeof(float)));
    }

    SunSdrTxDsp dsp;
    std::string error;
    if (!dsp.configure(SunSdrTxMode::Nfm, SunSdrTxDsp::defaultFilter(SunSdrTxMode::Nfm), &error)) {
        std::printf("configure failed: %s\n", error.c_str());
        return r;
    }
    dsp.setMicrophoneGain(micGainFromSlider(micSlider));
    dsp.setProcessor(procOn, procLevel * 0.2);   // SunSdrBackend::setSpeechProcessor
    dsp.setLevelerEnabled(leveler);
    dsp.setVhfOutputProfile(true);               // 2 m
    std::vector<std::complex<float>> iq;
    dsp.setPacketHandler([&](std::span<const std::complex<float>> p) {
        iq.insert(iq.end(), p.begin(), p.end());
    });
    if (!dsp.beginSession())
        return r;
    std::array<float, SunSdrTxDsp::kInputSamples> block{};
    // 200 ms of silence first, like the PTT lead before audio starts.
    std::vector<float> feed(9600, 0.0F);
    feed.insert(feed.end(), mono48.begin(), mono48.end());
    feed.resize(feed.size() + gPad48, 0.0F);
    for (std::size_t i = 0; i + block.size() <= feed.size(); i += block.size()) {
        std::copy_n(feed.begin() + static_cast<std::ptrdiff_t>(i), block.size(), block.begin());
        dsp.processMicrophone(block);
    }
    dsp.endSession();
    if (iq.size() < 2)
        return r;

    // FM discriminator -> instantaneous frequency in Hz.
    const double fs = kTxWireRateHz;
    std::vector<float> disc(iq.size() - 1);
    std::vector<double> absDev;
    for (std::size_t i = 1; i < iq.size(); ++i) {
        const double hz = std::arg(iq[i] * std::conj(iq[i - 1])) * fs / (2.0 * std::numbers::pi);
        disc[i - 1] = static_cast<float>(hz / 5000.0);
        if (std::abs(iq[i]) > 0.05F)
            absDev.push_back(std::abs(hz));
    }
    // Pipeline delay through the SunSDR TX DSP: input audio starts at 200 ms
    // and ends at 200 ms + modem audio length; find the same edges on the
    // modulated IQ (|deviation| above 300 Hz with the carrier present).
    {
        const double inStartMs = 200.0;
        double inEndMs = inStartMs;
        for (std::size_t i = mono48.size(); i-- > 0;) {
            if (std::abs(mono48[i]) > 1e-3F) {
                inEndMs = inStartMs + 1000.0 * static_cast<double>(i) / 48000.0;
                break;
            }
        }
        long first = -1, last = -1;
        for (std::size_t i = 1; i < iq.size(); ++i) {
            const double hz = std::abs(std::arg(iq[i] * std::conj(iq[i - 1])) * fs
                                       / (2.0 * std::numbers::pi));
            if (std::abs(iq[i]) > 0.05F && hz > 300.0 && hz < 6000.0) {
                if (first < 0) first = static_cast<long>(i);
                last = static_cast<long>(i);
            }
        }
        r.lastActiveIq = last;
        r.delayStartMs = 1000.0 * first / fs - inStartMs;
        r.delayEndMs = 1000.0 * last / fs - inEndMs;
    }
    std::sort(absDev.begin(), absDev.end());
    r.peakDevHz = absDev.empty() ? 0.0 : absDev.back();
    r.p99DevHz = absDev.empty() ? 0.0 : absDev[absDev.size() * 99 / 100];

    // De-emphasis as a typical NBFM receiver: single pole, 750 us (212 Hz).
    std::vector<float> deemph(disc.size());
    {
        const double a = std::exp(-1.0 / (fs * 750e-6));
        double y = 0.0;
        for (std::size_t i = 0; i < disc.size(); ++i) {
            y = a * y + (1.0 - a) * disc[i];
            deemph[i] = static_cast<float>(y * 8.0);   // makeup gain; decoder is level-tolerant
        }
    }

    auto to24k = [&](const std::vector<float>& in) {
        Resampler down(fs, 24'000, 8192);
        std::vector<float> out;
        for (std::size_t i = 0; i < in.size(); i += 4096) {
            const int n = static_cast<int>(std::min<std::size_t>(4096, in.size() - i));
            const QByteArray o = down.process(in.data() + i, n);
            const auto* f = reinterpret_cast<const float*>(o.constData());
            out.insert(out.end(), f, f + o.size() / static_cast<int>(sizeof(float)));
        }
        for (float& v : out)
            v = std::clamp(v * 0.5F, -1.0F, 1.0F);
        return out;
    };
    r.decodedFlat = decode(to24k(disc));
    r.decodedDeemph = decode(to24k(deemph));
    // Transmitter cut off early: carrier and modulation stop `cut` ms before
    // the modem's audio ends on air (what an early unkey does).
    for (int cut : {0, 10, 20, 30, 40, 50, 60, 80, 100}) {
        const long keep = r.lastActiveIq - static_cast<long>(cut * fs / 1000.0);
        if (keep <= 0)
            continue;
        std::vector<float> clipped(deemph.begin(), deemph.begin() + keep);
        clipped.resize(deemph.size(), 0.0F);   // then silence / noise floor
        r.cutDecodes.push_back({cut, decode(to24k(clipped))});
    }
    r.ok = true;
    return r;
}

// ── Analyse a received recording (raw float32 mono, 24 kHz) ────────────────
// Make one from any recording with:
//   ffmpeg -i rec.m4a -ac 1 -ar 24000 -f f32le rec.f32
int analyseRecording(const char* path)
{
    std::FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::printf("cannot open %s\n", path);
        return 2;
    }
    std::vector<float> a;
    float buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, sizeof(float), 4096, f)) > 0)
        a.insert(a.end(), buf, buf + n);
    std::fclose(f);
    const double fs = 24000.0;
    std::printf("recording: %.2f s\n", a.size() / fs);

    // Normalise to -6 dBFS peak so level is never the variable.
    float peak = 0.0F;
    for (float v : a) peak = std::max(peak, std::abs(v));
    if (peak > 0.0F)
        for (float& v : a) v *= 0.5F / peak;

    // Bursts: 10 ms RMS windows above 20% of the loudest window.
    const int win = 240;
    std::vector<double> rms;
    for (std::size_t i = 0; i + win <= a.size(); i += win) {
        double s = 0;
        for (int k = 0; k < win; ++k) s += a[i + k] * a[i + k];
        rms.push_back(std::sqrt(s / win));
    }
    const double maxR = rms.empty() ? 0.0 : *std::max_element(rms.begin(), rms.end());
    struct Burst { std::size_t from, to; };
    std::vector<Burst> bursts;
    for (std::size_t w = 0; w < rms.size(); ++w) {
        if (rms[w] < 0.2 * maxR) continue;
        if (!bursts.empty() && w <= bursts.back().to + 3) { bursts.back().to = w; continue; }
        bursts.push_back({w, w});
    }
    for (const Burst& b : bursts) {
        const double dur = (b.to - b.from + 1) * 10.0;
        if (dur < 150.0) continue;
        std::printf("\nburst at %.2f s, %.0f ms\n", b.from * 0.01, dur);
        // Dropouts inside the burst: 10 ms windows under 30% of the burst median.
        std::vector<double> in(rms.begin() + b.from, rms.begin() + b.to + 1);
        std::vector<double> sorted = in;
        std::sort(sorted.begin(), sorted.end());
        const double med = sorted[sorted.size() / 2];
        int drops = 0;
        for (std::size_t w = 0; w < in.size(); ++w)
            if (in[w] < 0.3 * med) {
                ++drops;
                if (drops <= 8)
                    std::printf("  dropout at +%zu ms (level %.0f%% of median)\n", w * 10,
                                100.0 * in[w] / med);
            }
        std::printf("  dropouts: %d\n", drops);
        // Tone spectrum, 800-2800 Hz in 10 Hz steps (Goertzel over the burst).
        const std::size_t s0 = b.from * win, s1 = (b.to + 1) * win;
        std::vector<std::pair<double, double>> spec;
        for (double hz = 800; hz <= 2800; hz += 10) {
            const double w0 = 2.0 * std::numbers::pi * hz / fs;
            const double c = 2.0 * std::cos(w0);
            double q1 = 0, q2 = 0;
            for (std::size_t i = s0; i < s1; ++i) {
                const double q0 = c * q1 - q2 + a[i];
                q2 = q1; q1 = q0;
            }
            spec.push_back({hz, q1 * q1 + q2 * q2 - c * q1 * q2});
        }
        auto peakIn = [&](double lo, double hi) {
            std::pair<double, double> best{0, -1};
            for (auto& p : spec)
                if (p.first >= lo && p.first <= hi && p.second > best.second) best = p;
            return best;
        };
        const auto mk = peakIn(1000, 1600), sp = peakIn(1800, 2600);
        std::printf("  mark tone peak  %.0f Hz (expect 1200)\n", mk.first);
        std::printf("  space tone peak %.0f Hz (expect 2200)\n", sp.first);
        std::printf("  space/mark level %.1f dB (flat ~0; de-emphasised ~ -5)\n",
                    10.0 * std::log10(sp.second / std::max(1e-12, mk.second)));
        // Decode this burst (with 300 ms either side) at speed factors.
        const std::size_t pad = static_cast<std::size_t>(0.3 * fs);
        const std::size_t from = s0 > pad ? s0 - pad : 0, to = std::min(a.size(), s1 + pad);
        std::vector<float> seg(a.begin() + from, a.begin() + to);
        std::printf("  decode at speed:");
        for (double k : {1.00, 0.97, 0.98, 0.99, 1.01, 1.02, 1.03, 0.95, 1.05}) {
            std::vector<float> r;
            if (k == 1.00) {
                r = seg;
            } else {
                Resampler rs(fs, fs / k, 8192);
                for (std::size_t i = 0; i < seg.size(); i += 4096) {
                    const int m = static_cast<int>(std::min<std::size_t>(4096, seg.size() - i));
                    const QByteArray o = rs.process(seg.data() + i, m);
                    const auto* p = reinterpret_cast<const float*>(o.constData());
                    r.insert(r.end(), p, p + o.size() / static_cast<int>(sizeof(float)));
                }
            }
            std::printf("  x%.2f=%d", k, decode(r));
        }
        std::printf("\n");
    }
    // Whole file, normal speed, so ordinary stations in the recording count too.
    std::printf("\nwhole recording decodes: %d frame(s)\n", decode(a));
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc > 1)
        return analyseRecording(argv[1]);

    // Sanity: the modem's own audio, straight into its own decoder.
    {
        const Ax25TransmitResult tx = ax25BuildTransmitAudio(
            ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200),
            QStringLiteral("K0KOZ-7>APZATH,WIDE1-1,WIDE2-1::WXBOT    :FM19hb{1"),
            QStringLiteral("K0KOZ-7"));
        std::vector<float> m(static_cast<std::size_t>(tx.audioFrames));
        const auto* st = reinterpret_cast<const float*>(tx.stereoFloat32Pcm.constData());
        for (int i = 0; i < tx.audioFrames; ++i)
            m[static_cast<std::size_t>(i)] = st[i * 2];
        m.resize(m.size() + 2400, 0.0F);
        std::printf("baseline (no radio): decoded=%d  audio rms=%.1f dBFS peak=%.1f dBFS\n",
                    decode(m), tx.rmsDbfs, tx.peakDbfs);
    }

    struct Case { const char* name; int mic; bool proc; int procLevel; bool leveler; };
    const Case cases[] = {
        {"mic 50, PROC off",        50, false,  0, true},
        {"mic 74, PROC off",        74, false,  0, true},
        {"mic 100, PROC off",      100, false,  0, true},
        {"mic 74, PROC on lvl 25",  74, true,  25, true},
        {"mic 74, PROC on lvl 50",  74, true,  50, true},
        {"mic 74, PROC on lvl 100", 74, true, 100, true},
        {"mic 74, leveler off",     74, false,  0, false},
    };
    std::printf("%-26s %10s %10s %8s %8s %9s %9s\n", "case", "peakDev", "p99Dev", "flat",
                "deemph", "dlyStart", "dlyEnd");
    for (const Case& c : cases) {
        const Result r = run(c.mic, c.proc, c.procLevel, c.leveler);
        if (!r.ok) {
            std::printf("%-26s FAILED TO RUN\n", c.name);
            continue;
        }
        std::printf("%-26s %8.0fHz %8.0fHz %8d %8d %7.1fms %7.1fms\n", c.name, r.peakDevHz,
                    r.p99DevHz, r.decodedFlat, r.decodedDeemph, r.delayStartMs, r.delayEndMs);
        if (&c == &cases[1]) {
            std::printf("    early-unkey sweep (mic 74):");
            for (const auto& [cut, n] : r.cutDecodes)
                std::printf("  -%dms=%d", cut, n);
            std::printf("\n");
        }
    }

    // The modem's frame end versus the TX DSP pipeline. The app used to stop
    // feeding at the last flag (0 ms); kTxDspFlushMs now appends 200 ms.
    std::printf("\nsilence fed after the frame (mic 74, as the app):\n");
    for (const int padMs : {0, 100, 200, 300, 400, 500, 700}) {
        gPad24 = 24 * padMs;
        gPad48 = 0;
        const Result r = run(74, false, 0, true);
        std::printf("  %3d ms  decoded flat=%d deemph=%d\n", padMs, r.decodedFlat,
                    r.decodedDeemph);
    }
    return 0;
}
