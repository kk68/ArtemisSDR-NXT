// SPDX-License-Identifier: GPL-3.0-or-later
// Signal identification: synthetic transmissions of each kind, FM (or not)
// modulated to IQ at the SunSDR's 192 kS/s DSP rate with a slice offset and
// noise, must come out of sigid::Classifier as one burst of the right kind.
// An AX.25 packet must also decode back to the bytes that were sent.
//
// With file arguments (IQ captures written with ARTEMIS_DV_CAPTURE=1), each
// is run through the classifier and every burst's analysis printed.

#include "core/sigid/SignalClassifier.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace AetherSDR::sigid;

namespace {

int g_failures = 0;
constexpr double kPi = std::numbers::pi;
constexpr double kRate = 192000.0;
constexpr double kOffset = 30000.0;   // slice 30 kHz above the IQ centre

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("[%s] %-46s %s\n", ok ? " OK " : "FAIL", name, detail.c_str());
    if (!ok) ++g_failures;
}

void print(const Analysis& a)
{
    std::printf("       %s%s (%d%%), %.1f s\n", a.ongoing ? "[so far] " : "", a.label.c_str(),
                a.confidence, a.durationSeconds);
    for (const auto& e : a.evidence)
        std::printf("         - %s\n", e.c_str());
}

std::vector<Analysis> classify(const std::vector<std::complex<float>>& iq, double rate, double offset,
                               bool verbose = false)
{
    std::vector<Analysis> out;
    Classifier::Callbacks cb;
    cb.burst = [&](Burst&& b) {
        Analysis a = analyse(b);
        if (verbose)
            print(a);
        if (!b.ongoing)
            out.push_back(std::move(a));
    };
    Classifier c(rate, std::move(cb));
    constexpr std::size_t kChunk = 4096;
    for (std::size_t i = 0; i < iq.size(); i += kChunk)
        c.process(iq.data() + i, std::min(kChunk, iq.size() - i), offset);
    return out;
}

// Noise, then `modulated` (complex baseband at kRate, 0 Hz = the slice), then noise.
std::vector<std::complex<float>> onAir(const std::vector<std::complex<float>>& modulated, std::mt19937& rng)
{
    std::normal_distribution<float> g(0.0f, 0.07f);   // about 30 dB SNR in the channel
    const std::size_t lead = static_cast<std::size_t>(3.0 * kRate);
    const std::size_t tail = static_cast<std::size_t>(1.5 * kRate);
    std::vector<std::complex<float>> iq(lead + modulated.size() + tail);
    for (std::size_t i = 0; i < iq.size(); ++i) {
        std::complex<float> s{};
        if (i >= lead && i < lead + modulated.size())
            s = modulated[i - lead];
        const double ph = 2.0 * kPi * kOffset * static_cast<double>(i) / kRate;
        iq[i] = s * std::complex<float>(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)))
            + std::complex<float>(g(rng), g(rng));
    }
    return iq;
}

std::vector<std::complex<float>> fm(const std::vector<double>& deviationHz)
{
    std::vector<std::complex<float>> out(deviationHz.size());
    double ph = 0.0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        ph += 2.0 * kPi * deviationHz[i] / kRate;
        out[i] = std::polar(1.0f, static_cast<float>(ph));
    }
    return out;
}

// Symbols (levels in Hz) at `baud`, Gaussian or raised-cosine-ish smoothing.
std::vector<double> shaped(const std::vector<double>& levels, double baud, double bt)
{
    const double sps = kRate / baud;
    std::vector<double> nrz(static_cast<std::size_t>(levels.size() * sps));
    for (std::size_t i = 0; i < nrz.size(); ++i)
        nrz[i] = levels[std::min(levels.size() - 1, static_cast<std::size_t>(i / sps))];
    // Gaussian filter with the given BT.
    const double sigma = std::sqrt(std::log(2.0)) / (2.0 * kPi * bt) * sps;
    const int half = static_cast<int>(3 * sigma) + 1;
    std::vector<double> h(2 * half + 1);
    double sum = 0.0;
    for (int k = -half; k <= half; ++k)
        sum += h[k + half] = std::exp(-0.5 * (k / sigma) * (k / sigma));
    std::vector<double> out(nrz.size(), 0.0);
    for (std::size_t i = 0; i < nrz.size(); ++i) {
        double acc = 0.0;
        for (int k = -half; k <= half; ++k) {
            const auto j = static_cast<std::ptrdiff_t>(i) + k;
            acc += h[k + half] * nrz[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(j, 0, static_cast<std::ptrdiff_t>(nrz.size()) - 1))];
        }
        out[i] = acc / sum;
    }
    return out;
}

const Analysis* only(const std::vector<Analysis>& v)
{
    const Analysis* found = nullptr;
    for (const auto& a : v)
        if (a.kind != Kind::TooShort) {
            if (found)
                return nullptr;
            found = &a;
        }
    return found;
}

void expect(const char* name, const std::vector<Analysis>& got, Kind kind)
{
    const Analysis* a = only(got);
    report(name, a && a->kind == kind,
           a ? a->label : std::to_string(got.size()) + " bursts (want exactly one)");
    if (a && a->kind != kind)
        print(*a);
}

// ---- AX.25 ----

void addr(std::vector<std::uint8_t>& out, const char* call, int ssid, bool last)
{
    for (int i = 0; i < 6; ++i)
        out.push_back(static_cast<std::uint8_t>((i < static_cast<int>(std::strlen(call)) ? call[i] : ' ') << 1));
    out.push_back(static_cast<std::uint8_t>(0x60 | (ssid << 1) | (last ? 1 : 0)));
}

std::uint16_t fcs(const std::vector<std::uint8_t>& b)
{
    std::uint16_t crc = 0xFFFF;
    for (auto x : b) {
        crc ^= x;
        for (int k = 0; k < 8; ++k)
            crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0x8408) : static_cast<std::uint16_t>(crc >> 1);
    }
    return static_cast<std::uint16_t>(crc ^ 0xFFFF);
}

std::vector<double> afskAudio(const std::vector<std::uint8_t>& frame, double peakDevHz)
{
    std::vector<int> bits;   // on-air bits before NRZI
    const auto flag = [&] { for (int k = 0; k < 8; ++k) bits.push_back((0x7E >> k) & 1); };
    for (int i = 0; i < 40; ++i) flag();
    std::vector<std::uint8_t> withFcs = frame;
    const std::uint16_t c = fcs(frame);
    withFcs.push_back(static_cast<std::uint8_t>(c & 0xFF));
    withFcs.push_back(static_cast<std::uint8_t>(c >> 8));
    int ones = 0;
    for (auto byte : withFcs)
        for (int k = 0; k < 8; ++k) {
            const int b = (byte >> k) & 1;
            bits.push_back(b);
            ones = b ? ones + 1 : 0;
            if (ones == 5) { bits.push_back(0); ones = 0; }
        }
    for (int i = 0; i < 4; ++i) flag();
    // NRZI: a 0 changes the tone, a 1 keeps it. Mark (1200) first.
    std::vector<double> audio;
    const double sps = kRate / 1200.0;
    int tone = 1;
    double ph = 0.0;
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if (!bits[i]) tone ^= 1;
        const std::size_t from = static_cast<std::size_t>(i * sps), to = static_cast<std::size_t>((i + 1) * sps);
        for (std::size_t n = from; n < to; ++n) {
            ph += 2.0 * kPi * (tone ? 1200.0 : 2200.0) / kRate;
            audio.push_back(peakDevHz * std::sin(ph));
        }
    }
    return audio;
}

// ---- tests ----

void testNoise(std::mt19937& rng)
{
    const auto got = classify(onAir(std::vector<std::complex<float>>(static_cast<std::size_t>(6 * kRate)), rng), kRate, kOffset);
    report("noise only: no signal reported", only(got) == nullptr && got.empty(),
           std::to_string(got.size()) + " bursts");
}

void testCarrier(std::mt19937& rng)
{
    std::vector<double> dev(static_cast<std::size_t>(1.5 * kRate), 350.0);   // carrier 350 Hz off
    expect("carrier", classify(onAir(fm(dev), rng), kRate, kOffset), Kind::Carrier);
}

void testFmVoice(std::mt19937& rng)
{
    // Band-limited noise standing in for speech, syllable-rate envelope, CTCSS 100 Hz.
    const std::size_t n = static_cast<std::size_t>(3.0 * kRate);
    std::normal_distribution<double> g(0.0, 1.0);
    std::vector<double> w(n);
    for (auto& v : w) v = g(rng);
    std::vector<double> audio(n, 0.0);
    double lp1 = 0.0, lp2 = 0.0, hp = 0.0, prev = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        lp1 += 0.09 * (w[i] - lp1);       // ~3 kHz
        lp2 += 0.09 * (lp1 - lp2);
        hp = 0.99 * (hp + lp2 - prev);    // ~300 Hz
        prev = lp2;
        const double env = 0.6 + 0.4 * std::sin(2.0 * kPi * 4.0 * i / kRate);
        audio[i] = hp * env;
    }
    double rms = 0.0;
    for (double v : audio) rms += v * v;
    rms = std::sqrt(rms / n);
    std::vector<double> dev(n);
    for (std::size_t i = 0; i < n; ++i)
        dev[i] = audio[i] / rms * 1500.0 + 600.0 * std::sin(2.0 * kPi * 100.0 * i / kRate);
    const auto got = classify(onAir(fm(dev), rng), kRate, kOffset);
    expect("analog FM voice", got, Kind::AnalogFm);
    const Analysis* a = only(got);
    report("analog FM voice: CTCSS 100.0 Hz found", a && std::abs(a->ctcssHz - 100.0) < 0.05,
           a ? std::to_string(a->ctcssHz) : "");
}

void testLongCarrier(std::mt19937& rng)
{
    // Longer than the 8 s analysis window: the final verdict must still have signal to go on.
    std::vector<double> dev(static_cast<std::size_t>(8.3 * kRate), -500.0);
    expect("carrier just over the 8 s window", classify(onAir(fm(dev), rng), kRate, kOffset), Kind::Carrier);
}

void testP25(std::mt19937& rng)
{
    // A short P25 data burst: 8 TDUs back to back (frame sync, NID with NAC 088 and
    // DUID 3, padding), C4FM levels +-600/+-1800 Hz, about 120 ms. Noisier than the rest.
    const std::uint64_t sync = 0x5575F5FF77FFull;
    const double lv[4] = {600.0, 1800.0, -600.0, -1800.0};   // dibit 00 01 10 11
    std::vector<double> levels;
    for (int f = 0; f < 8; ++f) {
        for (int i = 0; i < 24; ++i) levels.push_back(lv[(sync >> (46 - 2 * i)) & 3]);
        const int nid16 = (0x088 << 4) | 0x3;
        for (int i = 0; i < 8; ++i) levels.push_back(lv[(nid16 >> (14 - 2 * i)) & 3]);
        for (int i = 0; i < 40; ++i) levels.push_back(lv[rng() & 3]);
    }
    std::vector<std::complex<float>> burst = fm(shaped(levels, 4800.0, 0.5));
    for (auto& z : burst) z *= 0.35f;   // ~ 12 dB over the noise
    const auto got = classify(onAir(burst, rng), kRate, kOffset);
    expect("P25 data burst (120 ms, weak)", got, Kind::P25);
    const Analysis* a = only(got);
    report("P25: NAC 088 read from the NID", a && a->p25Nac == 0x088,
           a ? std::to_string(a->p25Nac) : "");
}

void testAprs(std::mt19937& rng)
{
    std::vector<std::uint8_t> frame;
    addr(frame, "APRS", 0, false);
    addr(frame, "N0CALL", 9, false);
    addr(frame, "WIDE1", 1, true);
    frame.push_back(0x03);
    frame.push_back(0xF0);
    const char* info = "!3900.00N/07700.00W>Signal ID test";
    frame.insert(frame.end(), info, info + std::strlen(info));
    const auto got = classify(onAir(fm(afskAudio(frame, 3000.0)), rng), kRate, kOffset);
    expect("APRS packet (1200-baud AFSK)", got, Kind::Afsk1200);
    const Analysis* a = only(got);
    report("APRS packet: frame decodes to the bytes sent",
           a && a->packets.size() == 1 && a->packets[0] == frame,
           a ? std::to_string(a->packets.size()) + " frame(s)" : "");
    bool aprs = false;
    const std::string text = a && !a->packets.empty() ? describeAx25(a->packets[0], &aprs) : std::string();
    report("APRS packet: described as APRS with its path",
           aprs && text == "N0CALL-9>APRS,WIDE1-1: !3900.00N/07700.00W>Signal ID test", text);
}

void testFsk4(std::mt19937& rng)
{
    std::vector<double> levels(static_cast<std::size_t>(2.0 * 4800));
    const double lv[] = {-1944.0, -648.0, 648.0, 1944.0};
    for (auto& l : levels) l = lv[rng() % 4];
    expect("4-level FSK 4800 baud (no DMR/Fusion sync)",
           classify(onAir(fm(shaped(levels, 4800.0, 0.6)), rng), kRate, kOffset), Kind::Fsk4_4800);
}

void testGmsk(std::mt19937& rng)
{
    std::vector<double> levels(static_cast<std::size_t>(2.0 * 4800));
    for (auto& l : levels) l = (rng() & 1) ? 1200.0 : -1200.0;
    expect("GMSK 4800 baud (D-STAR-like)",
           classify(onAir(fm(shaped(levels, 4800.0, 0.5)), rng), kRate, kOffset), Kind::Gmsk4800);
}

void testFsk9600(std::mt19937& rng)
{
    std::vector<double> levels(static_cast<std::size_t>(2.0 * 9600));
    for (auto& l : levels) l = (rng() & 1) ? 3000.0 : -3000.0;
    expect("FSK 9600 baud (G3RUH-like)",
           classify(onAir(fm(shaped(levels, 9600.0, 0.5)), rng), kRate, kOffset), Kind::Fsk9600);
}

void testTone(std::mt19937& rng)
{
    const std::size_t n = static_cast<std::size_t>(2.0 * kRate);
    std::vector<double> dev(n);
    for (std::size_t i = 0; i < n; ++i)
        dev[i] = 2500.0 * std::sin(2.0 * kPi * 1000.0 * i / kRate);
    expect("FM with a 1 kHz tone", classify(onAir(fm(dev), rng), kRate, kOffset), Kind::FmTone);
}

int runFile(const char* path)
{
    std::FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::printf("cannot open %s\n", path);
        return 1;
    }
    std::vector<std::complex<float>> iq;
    double offset = 0.0, rate = 0.0;
    for (;;) {
        double o, r;
        std::uint32_t n;
        if (std::fread(&o, 8, 1, f) != 1 || std::fread(&r, 8, 1, f) != 1 || std::fread(&n, 4, 1, f) != 1)
            break;
        const std::size_t at = iq.size();
        iq.resize(at + n);
        if (std::fread(iq.data() + at, 8, n, f) != n)
            break;
        offset = o;
        rate = r;
    }
    std::fclose(f);
    std::printf("%s: %.1f s at %.0f S/s, slice %.0f Hz from the IQ centre\n", path, iq.size() / rate, rate, offset);
    const auto got = classify(iq, rate, offset, true);
    for (const auto& a : got)
        for (const auto& p : a.packets) {
            std::printf("         packet:");
            for (auto c : p) std::printf(" %02X", c);
            std::printf("\n");
        }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc > 1) {
        for (int i = 1; i < argc; ++i)
            runFile(argv[i]);
        return 0;
    }
    std::mt19937 rng(11);
    testNoise(rng);
    testCarrier(rng);
    testFmVoice(rng);
    testTone(rng);
    testAprs(rng);
    testP25(rng);
    testLongCarrier(rng);
    testFsk4(rng);
    testGmsk(rng);
    testFsk9600(rng);
    std::printf("%s\n", g_failures ? "FAILURES" : "all passed");
    return g_failures ? 1 : 0;
}
