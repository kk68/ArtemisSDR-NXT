// SPDX-License-Identifier: GPL-3.0-or-later
// DMR receive: the FEC against published reference values, then a loopback.
// A repeater-style stream (voice call on one slot, idle bursts on the other,
// CACH with the TC bit) is 4FSK-modulated with RRC shaping to FM IQ at the
// SunSDR's 192 kS/s DSP rate, with a carrier offset, frequency error and noise,
// and must come back out of dmr::IqReceiver as the same call.

#include "core/dmr/DmrIqReceiver.h"

#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace AetherSDR::dmr;

namespace {

int g_failures = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("[%s] %-58s %s\n", ok ? " OK " : "FAIL", name, detail.c_str());
    if (!ok) ++g_failures;
}

constexpr double kRate = 192000.0;
constexpr int kSps = 40;   // 192000 / 4800
constexpr int kColorCode = 1;

bool g_privacy = false;   // build calls with the privacy service option set

LinkControl testLc()
{
    LinkControl lc;
    lc.options = g_privacy ? 0x40 : 0x00;
    lc.flco = 0;           // group call
    lc.dst = 3100;         // talkgroup
    lc.src = 3118001;      // radio ID
    return lc;
}

// ---- Reference checks ----------------------------------------------------------

void testGolayTable()
{
    // ETSI Golay(20,8) codewords as published (MMDVMHost ENCODING_TABLE_2087):
    // low byte = parity bits 11-4, high nibble = parity bits 3-1 + overall parity.
    const std::uint16_t table[] = {0x0000, 0xB08E, 0xE093, 0x501D, 0x70A9, 0xC027, 0x903A, 0x20B4,
                                   0x60DC, 0xD052, 0x804F, 0x30C1, 0x1075, 0xA0FB, 0xF0E6, 0x4068,
                                   0x7036, 0xC0B8, 0x90A5, 0x202B, 0x009F, 0xB011, 0xE00C, 0x5082};
    bool ok = true;
    for (int v = 0; v < 24; ++v) {
        const std::uint32_t code = golay2087Encode(static_cast<std::uint8_t>(v));
        const std::uint32_t parity12 = code & 0xFFF;
        const std::uint32_t expected = (static_cast<std::uint32_t>(table[v] & 0xFF) << 4)
            | (table[v] >> 12);
        ok = ok && parity12 == expected && (code >> 12) == static_cast<std::uint32_t>(v);
    }
    report("Golay(20,8) matches the published table", ok);

    std::uint8_t info = 0;
    const std::uint32_t code = golay2087Encode(0x19);
    const int d = golay2087Decode(code ^ 0x80041u, info);   // three bit errors
    report("Golay(20,8) corrects three errors", d == 3 && info == 0x19);
}

void testIdleBurstBptc()
{
    // A real idle (PR FILL) burst from MMDVMHost's DMR_IDLE_DATA.
    const std::uint8_t idle[33] = {
        0x53, 0xC2, 0x5E, 0xAB, 0xA8, 0x67, 0x1D, 0xC7, 0x38, 0x3B, 0xD9,
        0x36, 0x00, 0x0D, 0xFF, 0x57, 0xD7, 0x5D, 0xF5, 0xD0, 0x03, 0xF6,
        0xE4, 0x65, 0x17, 0x1B, 0x48, 0xCA, 0x6D, 0x4F, 0xC6, 0x10, 0xB4};
    std::uint8_t bits[kBurstBits];
    for (int i = 0; i < kBurstBits; ++i)
        bits[i] = (idle[i / 8] >> (7 - i % 8)) & 1u;
    std::uint8_t sync[kBurstBits];
    std::memcpy(sync, bits, sizeof(sync));
    burstSetSync(sync, SyncKind::BsData);
    report("BS data sync word sits at bits 108-155", std::memcmp(sync, bits, sizeof(bits)) == 0);

    std::uint8_t payload[196], out[96];
    burstPayload196(bits, payload);
    int corrected = -1;
    const bool ok = bptc19696Decode(payload, out, &corrected);
    report("BPTC(196,96) accepts a real idle burst untouched", ok && corrected == 0,
           "corrections " + std::to_string(corrected));
}

void testFecRoundTrips()
{
    const LinkControl lc = testLc();
    std::uint8_t full[196];
    encodeFullLc(lc, kVoiceLcHeaderMask, full);
    full[5] ^= 1; full[77] ^= 1; full[150] ^= 1;   // three scattered bit errors
    LinkControl got;
    report("Full LC survives three bit errors",
           decodeFullLc(full, kVoiceLcHeaderMask, got) && got == lc);
    report("Terminator mask is not accepted as a header",
           !decodeFullLc(full, kTerminatorLcMask, got));

    std::uint8_t emb[128];
    encodeEmbeddedLc(lc, emb);
    emb[40] ^= 1;
    report("Embedded LC survives one bit error", decodeEmbeddedLc(emb, got) && got == lc);

    std::uint8_t info = 0;
    report("QR(16,7) corrects two errors",
           qr1676Decode(static_cast<std::uint16_t>(qr1676Encode(0x5B) ^ 0x0210), info) == 2
               && info == 0x5B);
}

// ---- Stream builder ------------------------------------------------------------

struct Burst {
    std::uint8_t bits[kBurstBits]{};
    int slot{0};
};

Burst dataBurst(int slot, int dataType, const LinkControl* lc)
{
    Burst b;
    b.slot = slot;
    std::uint8_t payload[196]{};
    if (lc) {
        encodeFullLc(*lc, dataType == DtVoiceLcHeader ? kVoiceLcHeaderMask : kTerminatorLcMask,
                     payload);
    } else {
        std::uint8_t zero[96]{};
        bptc19696Encode(zero, payload);
    }
    burstSetPayload196(b.bits, payload);
    burstSetSlotType(b.bits, golay2087Encode(static_cast<std::uint8_t>((kColorCode << 4) | dataType)));
    burstSetSync(b.bits, SyncKind::BsData);
    return b;
}

Burst voiceBurst(int slot, int index, int counter, const std::uint8_t emb128[128])
{
    Burst b;
    b.slot = slot;
    std::uint8_t frames[3][9];
    for (int f = 0; f < 3; ++f)
        for (int k = 0; k < 9; ++k)
            frames[f][k] = static_cast<std::uint8_t>(counter * 31 + f * 7 + k * 13);
    burstSetVoiceFrames(b.bits, frames);
    if (index == 0) {
        burstSetSync(b.bits, SyncKind::BsVoice);
        return b;
    }
    // B: first fragment, C/D: continuation, E: last, F: none.
    const int lcss = index == 1 ? 1 : index == 4 ? 2 : index == 5 ? 0 : 3;
    burstSetEmb(b.bits, qr1676Encode(static_cast<std::uint8_t>((kColorCode << 3) | lcss)));
    if (index >= 1 && index <= 4)
        std::memcpy(b.bits + 116, emb128 + 32 * (index - 1), 32);
    return b;
}

// Slot `voiceSlot` carries: `headers` LC headers, `superframes` x 6 voice
// bursts, a terminator, then idle. The other slot is idle throughout.
std::vector<Burst> buildCall(int voiceSlot, int headers, int superframes, int idleAfter)
{
    const LinkControl lc = testLc();
    std::uint8_t emb[128];
    encodeEmbeddedLc(lc, emb);

    std::vector<Burst> slotBursts;
    for (int i = 0; i < headers; ++i)
        slotBursts.push_back(dataBurst(voiceSlot, DtVoiceLcHeader, &lc));
    int counter = 0;
    for (int sf = 0; sf < superframes; ++sf)
        for (int i = 0; i < 6; ++i)
            slotBursts.push_back(voiceBurst(voiceSlot, i, counter++, emb));
    slotBursts.push_back(dataBurst(voiceSlot, DtTerminatorWithLc, &lc));
    for (int i = 0; i < idleAfter; ++i)
        slotBursts.push_back(dataBurst(voiceSlot, DtIdle, nullptr));

    std::vector<Burst> stream;
    const int other = voiceSlot ^ 1;
    for (const Burst& b : slotBursts) {
        // TS1 goes first in every 60 ms frame.
        if (voiceSlot == 0) {
            stream.push_back(b);
            stream.push_back(dataBurst(other, DtIdle, nullptr));
        } else {
            stream.push_back(dataBurst(other, DtIdle, nullptr));
            stream.push_back(b);
        }
    }
    return stream;
}

std::vector<int> toSymbols(const std::vector<Burst>& bursts, std::mt19937& rng, int leadSymbols)
{
    std::vector<int> symbols;
    std::uniform_int_distribution<int> pick(0, 3);
    const int levels[4] = {3, 1, -1, -3};
    for (int i = 0; i < leadSymbols; ++i)
        symbols.push_back(levels[pick(rng)]);
    for (const Burst& b : bursts) {
        // CACH: TACT bits sit at CACH positions 0, 4, 8, 12, 14, 18, 22;
        // AT = 1 (busy), TC = slot. Short LC bits left at zero.
        std::uint8_t cach[24]{};
        cach[0] = 1;
        cach[4] = static_cast<std::uint8_t>(b.slot);
        for (int k = 0; k < 12; ++k)
            symbols.push_back(dibitToSymbol(cach[2 * k], cach[2 * k + 1]));
        for (int k = 0; k < kBurstSymbols; ++k)
            symbols.push_back(dibitToSymbol(b.bits[2 * k], b.bits[2 * k + 1]));
    }
    for (int i = 0; i < 400; ++i)   // tail so the last burst is fully heard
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
        v = static_cast<float>(v * kSps / sum);   // a held symbol keeps its level
    return h;
}

std::vector<std::complex<float>> modulate(const std::vector<int>& symbols, double offsetHz,
                                          double errorHz, double noise, bool invert,
                                          std::mt19937& rng)
{
    const auto h = rrcTaps(kSps, 0.2, 8);
    std::vector<float> impulses(symbols.size() * kSps + h.size(), 0.0f);
    for (std::size_t i = 0; i < symbols.size(); ++i)
        impulses[i * kSps] = static_cast<float>(symbols[i] * 648.0);   // taps sum to kSps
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
    int voiceFrames{0};
    int voiceSlotFrames[2]{};
    ChannelStatus lastStatus;
};

Captured run(const std::vector<std::complex<float>>& iq, double offsetHz, RxStats* statsOut = nullptr)
{
    Captured c;
    IqReceiver::Callbacks cb;
    cb.call = [&c](const CallEvent& e) { c.events.push_back(e); };
    cb.voice = [&c](int slot, const std::uint8_t*) {
        ++c.voiceFrames;
        ++c.voiceSlotFrames[slot & 1];
    };
    cb.status = [&c](const ChannelStatus& s) { c.lastStatus = s; };
    IqReceiver rx(kRate, std::move(cb));
    // Feed in uneven blocks like the backend does.
    std::size_t pos = 0;
    std::size_t block = 1000;
    while (pos < iq.size()) {
        const std::size_t n = std::min(block, iq.size() - pos);
        rx.process(iq.data() + pos, n, offsetHz);
        pos += n;
        block = block == 1000 ? 1537 : 1000;
    }
    if (statsOut) *statsOut = rx.stats();
    return c;
}

std::string describe(const Captured& c, const RxStats& st)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), "events %zu, frames %d, syncs %llu, hdr %llu, term %llu, emb %llu",
                  c.events.size(), c.voiceFrames,
                  static_cast<unsigned long long>(st.syncs),
                  static_cast<unsigned long long>(st.headers),
                  static_cast<unsigned long long>(st.terminators),
                  static_cast<unsigned long long>(st.embeddedLc));
    return buf;
}

void testCall(const char* name, int voiceSlot, int headers, int superframes, int skipBursts,
              double errorHz, double noise, bool invert, bool expectStartLc)
{
    std::mt19937 rng(1234 + voiceSlot * 7 + headers);
    auto bursts = buildCall(voiceSlot, headers, superframes, 6);
    bursts.erase(bursts.begin(), bursts.begin() + skipBursts);
    const auto symbols = toSymbols(bursts, rng, 173);
    const double offset = 37000.0;
    const auto iq = modulate(symbols, offset, errorHz, noise, invert, rng);
    RxStats st;
    const Captured c = run(iq, offset, &st);
    const LinkControl lc = testLc();

    int starts = 0, ends = 0;
    bool startLc = false, anyLc = false, endTerminated = false, slotOk = true;
    int endBursts = 0;
    for (const CallEvent& e : c.events) {
        slotOk = slotOk && e.slot == voiceSlot;
        if (e.hasLc && e.lc == lc) anyLc = true;
        if (e.kind == CallEvent::Kind::Start) {
            ++starts;
            startLc = e.hasLc && e.lc == lc;
        } else if (e.kind == CallEvent::Kind::End) {
            ++ends;
            endTerminated = e.terminated && e.hasLc && e.lc == lc;
            endBursts = e.voiceBursts;
        }
    }
    const bool ok = starts == 1 && ends == 1 && slotOk && anyLc && endTerminated
        && (!expectStartLc || startLc) && endBursts >= 6 * (superframes - 1)
        && c.lastStatus.colorCode == kColorCode;
    report(name, ok, describe(c, st) + ", voice bursts " + std::to_string(endBursts)
           + (c.lastStatus.inverted ? ", inverted" : ""));
}

void testNoiseOnly()
{
    std::mt19937 rng(99);
    std::normal_distribution<float> gauss(0.0f, 1.0f);
    std::vector<std::complex<float>> iq(static_cast<std::size_t>(kRate * 10));
    for (auto& v : iq)
        v = {gauss(rng), gauss(rng)};
    RxStats st;
    const Captured c = run(iq, 12500.0, &st);
    report("10 s of noise produces no calls", c.events.empty() && c.voiceFrames == 0,
           "locks " + std::to_string(st.locks));
}

} // namespace

// Replays recorded slice IQ (ARTEMIS_DV_CAPTURE files: blocks of
// double offsetHz, double rateHz, uint32 count, count x complex<float>)
// and prints what the receiver makes of it.
void testEncryptedCall()
{
    g_privacy = true;
    std::mt19937 rng(99);
    const auto bursts = buildCall(1, 3, 4, 6);
    const auto symbols = toSymbols(bursts, rng, 173);
    const double offset = 37000.0;
    const auto iq = modulate(symbols, offset, 0.0, 0.0, false, rng);
    g_privacy = false;
    RxStats st;
    const Captured c = run(iq, offset, &st);
    bool flagged = false;
    for (const auto& e : c.events)
        flagged = flagged || e.encrypted;
    char detail[128];
    std::snprintf(detail, sizeof detail, "events %zu, encrypted %d, frames to codec %d",
                  c.events.size(), flagged ? 1 : 0, c.voiceFrames);
    report("Encrypted call: flagged, no voice to the codec",
           !c.events.empty() && flagged && c.voiceFrames == 0, detail);
}

int replay(int argc, char** argv)
{
    for (int a = 1; a < argc; ++a) {
        std::FILE* f = std::fopen(argv[a], "rb");
        if (!f) { std::printf("%s: cannot open\n", argv[a]); continue; }
        std::vector<CallEvent> events;
        int frames = 0;
        IqReceiver::Callbacks cb;
        cb.call = [&](const CallEvent& e) { events.push_back(e); };
        cb.voice = [&](int, const std::uint8_t*) { ++frames; };
        std::unique_ptr<IqReceiver> rx;
        for (;;) {
            double offset = 0.0, rate = 0.0;
            std::uint32_t n = 0;
            if (std::fread(&offset, 8, 1, f) != 1 || std::fread(&rate, 8, 1, f) != 1
                || std::fread(&n, 4, 1, f) != 1)
                break;
            std::vector<std::complex<float>> iq(n);
            if (std::fread(iq.data(), 8, n, f) != n)
                break;
            if (!rx) rx = std::make_unique<IqReceiver>(rate, cb);
            rx->process(iq.data(), iq.size(), offset);
        }
        std::fclose(f);
        if (!rx) continue;
        const RxStats& st = rx->stats();
        std::printf("%s: syncs %llu data %llu idle %llu voice bursts %llu calls %llu, %d frames\n",
                    argv[a], (unsigned long long)st.syncs, (unsigned long long)st.dataBursts,
                    (unsigned long long)st.idle, (unsigned long long)st.voiceBursts,
                    (unsigned long long)st.calls, frames);
        for (const auto& e : events)
            std::printf("   call event kind %d slot %d cc %d lc %d\n", static_cast<int>(e.kind),
                        e.slot + 1, e.colorCode, e.hasLc ? 1 : 0);
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc > 1)
        return replay(argc, argv);
    testGolayTable();
    testIdleBurstBptc();
    testFecRoundTrips();

    testCall("TS2 call: header, 4 superframes, terminator", 1, 3, 4, 0, 0.0, 0.0, false, true);
    testCall("TS1 call with +350 Hz error and noise", 0, 2, 4, 0, 350.0, 0.2, false, true);
    testCall("Late entry: header and first bursts missed", 1, 3, 5, 2 * (3 + 2), -200.0, 0.1,
             false, false);
    testCall("Inverted deviation", 1, 3, 5, 0, 0.0, 0.05, true, false);
    testEncryptedCall();
    testNoiseOnly();

    if (g_failures) {
        std::printf("%d FAILED\n", g_failures);
        return 1;
    }
    std::printf("ALL PASSED\n");
    return 0;
}
