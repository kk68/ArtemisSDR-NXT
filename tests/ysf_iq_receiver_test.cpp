// SPDX-License-Identifier: GPL-3.0-or-later
// YSF receive: the FEC against known codewords and round trips with errors,
// then a loopback. A Fusion transmission (header, V/D mode 2 voice frames,
// terminator) is 4FSK-modulated with RRC shaping to FM IQ at the SunSDR's
// 192 kS/s DSP rate, with a carrier offset, frequency error and noise, and
// must come back out of ysf::IqReceiver as the same call and voice bits.

#include "core/ysf/YsfIqReceiver.h"

#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace AetherSDR::ysf;

namespace {

int g_failures = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("[%s] %-58s %s\n", ok ? " OK " : "FAIL", name, detail.c_str());
    if (!ok) ++g_failures;
}

constexpr double kRate = 192000.0;
constexpr int kSps = 40;   // 192000 / 4800
constexpr int kDgid = 0;

void field(std::uint8_t* out, const char* text)
{
    std::memset(out, ' ', kCallsignLength);
    std::memcpy(out, text, std::strlen(text));
}

// ---- FEC ---------------------------------------------------------------------------

void testGolay()
{
    // Golay(24,12) codewords as published in MMDVMHost's ENCODING_TABLE_24128.
    report("Golay(24,12) encodes 1 as 0x0018EB", golay24Encode(1) == 0x0018EB);
    report("Golay(24,12) encodes 2 as 0x00293E", golay24Encode(2) == 0x00293E);
    std::mt19937 rng(7);
    bool ok = true;
    for (int n = 0; n < 2000 && ok; ++n) {
        const std::uint32_t data = rng() & 0xFFF;
        std::uint32_t code = golay24Encode(data);
        for (int e = 0; e < 3; ++e)
            code ^= 1u << (rng() % 24);
        std::uint32_t out = 0;
        ok = golay24Decode(code, out) >= 0 && out == data;
    }
    report("Golay(24,12) corrects up to 3 errors", ok);
}

void testViterbi()
{
    std::mt19937 rng(11);
    std::uint8_t data[23]{};
    for (int i = 0; i < 22; ++i)
        data[i] = static_cast<std::uint8_t>(rng());
    std::uint8_t conv[45]{};
    convEncode(data, conv, 180);
    std::uint8_t pairs[360];
    for (int i = 0; i < 360; ++i)
        pairs[i] = bitAt(conv, i) ? 1 : 0;
    for (int i : {5, 77, 140, 251, 330})
        pairs[i] ^= 1;
    std::uint8_t out[23]{};
    const int metric = viterbiDecode(pairs, 180, out);
    report("Viterbi corrects 5 scattered errors", std::memcmp(out, data, 22) == 0 && metric == 5,
           "metric " + std::to_string(metric));
}

void testFrameFields()
{
    std::uint8_t frame[kFrameBytes]{};
    Fich in;
    in.fi = FiCommunications;
    in.cm = CmGroup1;
    in.fn = 5;
    in.ft = 6;
    in.dt = DtVdMode2;
    in.mr = 2;
    in.dev = true;
    in.dgid = 42;
    encodeFich(in, frame);
    for (int b : {40, 41, 99, 180, 233})
        frame[b >> 3] ^= static_cast<std::uint8_t>(0x80u >> (b & 7));
    Fich out;
    report("FICH round trip with 5 channel bit errors",
           decodeFich(frame, out) && out.fi == in.fi && out.fn == 5 && out.ft == 6 && out.dt == DtVdMode2
               && out.mr == 2 && out.dev && out.dgid == 42);

    std::uint8_t csd[20];
    field(csd, "ALL");
    field(csd + 10, "N0CALL");
    encodeDataChannel(csd, 0, frame);
    frame[kPayloadByte + 3] ^= 0x10;
    std::uint8_t csdOut[20];
    report("Header CSD1 round trip with 1 error", decodeDataChannel(frame, 0, csdOut)
           && callsignText(csdOut) == "ALL" && callsignText(csdOut + 10) == "N0CALL");

    std::uint8_t dch[10];
    field(dch, "N0CALL");
    encodeVd2Data(dch, frame);
    std::uint8_t dchOut[10];
    report("V/D mode 2 data channel round trip", decodeVd2Data(frame, dchOut) && callsignText(dchOut) == "N0CALL");

    std::uint8_t ambe[7] = {0xA5, 0x3C, 0x0F, 0xF0, 0x55, 0xAA, 0x80};
    encodeVd2Voice(ambe, 3, frame);
    // One bit of a repeated triplet: the majority vote fixes it.
    frame[kPayloadByte + (3 * 144 + 40) / 8] ^= static_cast<std::uint8_t>(0x80u >> ((3 * 144 + 40) & 7));
    std::uint8_t ambeOut[7];
    const int triplets = decodeVd2Voice(frame, 3, ambeOut);
    report("V/D mode 2 voice: 49 bits back, 1 triplet repaired",
           std::memcmp(ambe, ambeOut, 7) == 0 && triplets == 1, std::to_string(triplets) + " triplets");
}

// ---- Loopback ------------------------------------------------------------------------

std::vector<std::vector<std::uint8_t>> buildCall(int voiceFrames, bool header, int startFn)
{
    std::vector<std::vector<std::uint8_t>> frames;
    auto newFrame = [] {
        std::vector<std::uint8_t> f(kFrameBytes, 0);
        writeSync(f.data());
        return f;
    };
    Fich fich;
    fich.cm = CmGroup1;
    fich.dt = DtVdMode2;
    fich.mr = 0;
    fich.dgid = kDgid;
    fich.ft = 6;
    std::uint8_t csd1[20], csd2[20];
    field(csd1, "ALL");
    field(csd1 + 10, "N0CALL");
    field(csd2, "");
    field(csd2 + 10, "");
    if (header) {
        auto f = newFrame();
        fich.fi = FiHeader;
        fich.fn = 0;
        encodeFich(fich, f.data());
        encodeDataChannel(csd1, 0, f.data());
        encodeDataChannel(csd2, 1, f.data());
        frames.push_back(f);
    }
    for (int n = 0; n < voiceFrames; ++n) {
        auto f = newFrame();
        fich.fi = FiCommunications;
        fich.fn = (startFn + n) % 7;
        encodeFich(fich, f.data());
        std::uint8_t dch[10];
        switch (fich.fn) {
        case 0: field(dch, "ALL"); break;
        case 1: field(dch, "N0CALL"); break;
        default: field(dch, ""); break;
        }
        encodeVd2Data(dch, f.data());
        for (int b = 0; b < 5; ++b) {
            std::uint8_t ambe[7];
            for (int i = 0; i < 7; ++i)
                ambe[i] = static_cast<std::uint8_t>(n * 31 + b * 7 + i * 13);
            ambe[6] &= 0x80;
            encodeVd2Voice(ambe, b, f.data());
        }
        frames.push_back(f);
    }
    auto t = newFrame();
    fich.fi = FiTerminator;
    fich.fn = 0;
    encodeFich(fich, t.data());
    encodeDataChannel(csd1, 0, t.data());
    encodeDataChannel(csd2, 1, t.data());
    frames.push_back(t);
    return frames;
}

std::vector<int> toSymbols(const std::vector<std::vector<std::uint8_t>>& frames, std::mt19937& rng,
                           int leadSymbols)
{
    std::vector<int> symbols;
    std::uniform_int_distribution<int> pick(0, 3);
    const int levels[4] = {3, 1, -1, -3};
    for (int i = 0; i < leadSymbols; ++i)
        symbols.push_back(levels[pick(rng)]);
    for (const auto& f : frames) {
        for (int k = 0; k < kFrameSymbols; ++k) {
            const int dibit = (bitAt(f.data(), 2 * k) ? 2 : 0) | (bitAt(f.data(), 2 * k + 1) ? 1 : 0);
            symbols.push_back(dibit == 1 ? 3 : dibit == 0 ? 1 : dibit == 2 ? -1 : -3);
        }
    }
    for (int i = 0; i < 600; ++i)
        symbols.push_back(levels[pick(rng)]);
    return symbols;
}

std::vector<float> rrcTaps(int sps, double alpha, int span)
{
    const int taps = span * sps + 1;
    std::vector<float> h(static_cast<std::size_t>(taps));
    double sum = 0.0;
    for (int n = 0; n < taps; ++n) {
        const double t = static_cast<double>(n - taps / 2) / sps;
        double v;
        if (std::abs(t) < 1e-9)
            v = 1.0 - alpha + 4.0 * alpha / std::numbers::pi;
        else if (std::abs(std::abs(t) - 1.0 / (4.0 * alpha)) < 1e-9)
            v = alpha / std::sqrt(2.0)
                * ((1.0 + 2.0 / std::numbers::pi) * std::sin(std::numbers::pi / (4.0 * alpha))
                   + (1.0 - 2.0 / std::numbers::pi) * std::cos(std::numbers::pi / (4.0 * alpha)));
        else
            v = (std::sin(std::numbers::pi * t * (1.0 - alpha))
                 + 4.0 * alpha * t * std::cos(std::numbers::pi * t * (1.0 + alpha)))
                / (std::numbers::pi * t * (1.0 - (4.0 * alpha * t) * (4.0 * alpha * t)));
        h[static_cast<std::size_t>(n)] = static_cast<float>(v);
        sum += v;
    }
    for (float& v : h)
        v = static_cast<float>(v * kSps / sum);
    return h;
}

std::vector<std::complex<float>> modulate(const std::vector<int>& symbols, double offsetHz, double errorHz,
                                          double noise, bool invert, std::mt19937& rng)
{
    const auto h = rrcTaps(kSps, 0.2, 8);
    std::vector<float> impulses(symbols.size() * kSps + h.size(), 0.0f);
    for (std::size_t i = 0; i < symbols.size(); ++i)
        impulses[i * kSps] = static_cast<float>(symbols[i] * 900.0);   // +/-2.7 kHz outer
    std::vector<std::complex<float>> iq(impulses.size());
    std::normal_distribution<float> gauss(0.0f, static_cast<float>(noise));
    double phase = 0.0;
    for (std::size_t n = 0; n < impulses.size(); ++n) {
        double f = 0.0;
        for (std::size_t k = 0; k < h.size() && k <= n; ++k)
            f += impulses[n - k] * h[k];
        if (invert) f = -f;
        phase += 2.0 * std::numbers::pi * (f + offsetHz + errorHz) / kRate;
        iq[n] = std::complex<float>(static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase)))
            + std::complex<float>(gauss(rng), gauss(rng));
    }
    return iq;
}

struct Captured {
    std::vector<CallEvent> events;
    std::vector<std::vector<std::uint8_t>> voice;
};

Captured run(const std::vector<std::complex<float>>& iq, double offsetHz, RxStats* statsOut = nullptr)
{
    Captured c;
    IqReceiver::Callbacks cb;
    cb.call = [&](const CallEvent& e) { c.events.push_back(e); };
    cb.voice = [&](const std::uint8_t* a) { c.voice.emplace_back(a, a + 7); };
    IqReceiver rx(kRate, cb);
    for (std::size_t i = 0; i < iq.size(); i += 2048)
        rx.process(iq.data() + i, std::min<std::size_t>(2048, iq.size() - i), offsetHz);
    if (statsOut) *statsOut = rx.stats();
    return c;
}

void testCall(const char* name, int voiceFrames, bool header, int startFn, double errorHz, double noise,
              bool invert)
{
    std::mt19937 rng(4321 + voiceFrames + startFn);
    const auto frames = buildCall(voiceFrames, header, startFn);
    const auto symbols = toSymbols(frames, rng, 137);
    const double offset = 25000.0;
    const auto iq = modulate(symbols, offset, errorHz, noise, invert, rng);
    RxStats st;
    const Captured c = run(iq, offset, &st);

    bool ok = !c.events.empty() && c.events.front().kind == CallEvent::Kind::Start
        && c.events.back().kind == CallEvent::Kind::End && c.events.back().terminated;
    int starts = 0;
    for (const auto& e : c.events)
        starts += e.kind == CallEvent::Kind::Start ? 1 : 0;
    ok = ok && starts == 1;
    const CallEvent& last = c.events.empty() ? CallEvent{} : c.events.back();
    ok = ok && last.info.source == "N0CALL" && last.info.destination == "ALL"
        && last.info.dataType == DtVdMode2 && last.frames == voiceFrames;
    if (header)
        ok = ok && c.events.front().fromHeader && c.events.front().info.source == "N0CALL";
    // Every voice channel must come back bit for bit.
    bool voiceOk = static_cast<int>(c.voice.size()) == 5 * voiceFrames;
    for (std::size_t i = 0; voiceOk && i < c.voice.size(); ++i) {
        const int n = static_cast<int>(i / 5), b = static_cast<int>(i % 5);
        for (int k = 0; k < 7; ++k) {
            std::uint8_t want = static_cast<std::uint8_t>(n * 31 + b * 7 + k * 13);
            if (k == 6) want &= 0x80;
            voiceOk = voiceOk && c.voice[i][static_cast<std::size_t>(k)] == want;
        }
    }
    char detail[160];
    std::snprintf(detail, sizeof(detail), "events %zu, voice %zu, frames %d, src '%s', fich %llu/%llu",
                  c.events.size(), c.voice.size(), last.frames, last.info.source.c_str(),
                  static_cast<unsigned long long>(st.fichOk), static_cast<unsigned long long>(st.fichBad));
    report(name, ok && voiceOk, detail);
}

void testNoiseOnly()
{
    std::mt19937 rng(99);
    std::normal_distribution<float> gauss(0.0f, 1.0f);
    std::vector<std::complex<float>> iq(static_cast<std::size_t>(kRate * 10));
    for (auto& v : iq)
        v = {gauss(rng), gauss(rng)};
    RxStats st;
    const Captured c = run(iq, 25000.0, &st);
    report("10 s of noise produces no calls", c.events.empty() && c.voice.empty() && st.locks == 0,
           "locks " + std::to_string(st.locks));
}

} // namespace

int main()
{
    testGolay();
    testViterbi();
    testFrameFields();
    testCall("DN call with header, clean", 14, true, 0, 0.0, 0.0, false);
    testCall("DN call, +400 Hz error and noise", 14, true, 0, 400.0, 0.2, false);
    testCall("DN call joined late (no header)", 16, false, 5, 0.0, 0.1, false);
    testCall("DN call, inverted deviation", 10, true, 0, -250.0, 0.1, true);
    testNoiseOnly();
    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures ? 1 : 0;
}
