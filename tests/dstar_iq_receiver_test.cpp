// SPDX-License-Identifier: GPL-3.0-or-later
// Loopback: a CRDV-built D-STAR transmission, GMSK-modulated to FM IQ at the
// SunSDR's 192 kS/s DSP rate with a carrier offset, frequency error, noise and
// a random timing phase, must come back out of dstar::IqReceiver intact.

#include "core/dstar/DStarIqReceiver.h"

#include <crdv.h>

#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using AetherSDR::dstar::IqReceiver;
using AetherSDR::dstar::RxHeader;

namespace {

int g_failures = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("[%s] %-58s %s\n", ok ? " OK " : "FAIL", name, detail.c_str());
    if (!ok) ++g_failures;
}

void setField(char* dst, std::size_t size, const char* text)
{
    std::memset(dst, ' ', size);
    std::memcpy(dst, text, std::min(size, std::strlen(text)));
}

constexpr double kRate = 192000.0;
constexpr unsigned kSps = 40;   // 192000 / 4800

std::vector<std::uint8_t> buildTransmission(const char* message, int frames, unsigned preambleBits)
{
    crdv_header_fields f{};
    setField(f.rpt2, 8, "W4ABC  G");
    setField(f.rpt1, 8, "W4ABC  B");
    setField(f.urcall, 8, "CQCQCQ");
    setField(f.mycall, 8, "K0KOZ");
    setField(f.suffix, 4, "TEST");
    std::uint8_t header[CRDV_HEADER_BYTES];
    crdv_header_pack(&f, header);

    std::vector<std::uint8_t> bits(preambleBits + 15 + CRDV_PROTECTED_BITS);
    std::size_t written = 0;
    crdv_transmission_prefix(header, preambleBits, bits.data(), bits.size(), &written);
    bits.resize(written);

    std::uint8_t msg[CRDV_MESSAGE_BYTES];
    setField(reinterpret_cast<char*>(msg), sizeof(msg), message);
    static const char dataSync[] = "101010101011010001101000";
    for (int i = 0; i < frames; ++i) {
        std::uint8_t ambe[CRDV_AMBE_BYTES];
        for (unsigned k = 0; k < CRDV_AMBE_BYTES; ++k)
            ambe[k] = static_cast<std::uint8_t>(i * 7 + k * 13);
        std::uint8_t slow[3] = {0x66, 0x66, 0x66};
        const int pos = i % 21;
        if (pos >= 1 && pos <= 8) {
            std::uint8_t first[3], second[3];
            crdv_message_block(msg, static_cast<unsigned>((pos - 1) / 2 + 1), first, second);
            std::memcpy(slow, pos % 2 == 1 ? first : second, 3);
        } else {
            crdv_slow_xor(slow);
        }
        std::uint8_t frame[96];
        crdv_voice_frame_pack(ambe, slow, frame);
        if (pos == 0) {
            for (int k = 0; k < 24; ++k)
                frame[72 + k] = static_cast<std::uint8_t>(dataSync[k] == '1');
        }
        bits.insert(bits.end(), frame, frame + 96);
    }
    std::uint8_t last[48];
    crdv_last_frame_bits(last);
    bits.insert(bits.end(), last, last + 48);
    return bits;
}

std::vector<std::complex<float>> modulate(const std::vector<std::uint8_t>& bits, double offsetHz,
                                          double invert, std::mt19937& rng, double noise)
{
    std::vector<float> taps(crdv_gaussian_tap_count(kSps, 4));
    crdv_gaussian_taps(0.5, kSps, 4, taps.data(), taps.size());
    crdv_modulator_config cfg{taps.data(), taps.size(), kSps, 1.0f, false};
    std::vector<float> freq(bits.size() * kSps);
    std::size_t written = 0;
    crdv_modulate_discriminator(bits.data(), bits.size(), &cfg, freq.data(), freq.size(), &written);
    freq.resize(written);

    std::normal_distribution<float> gauss(0.0f, static_cast<float>(noise));
    std::uniform_int_distribution<int> lead(int(0.2 * kRate), int(0.3 * kRate));
    std::vector<std::complex<float>> iq;
    auto addNoise = [&](int n) {
        for (int k = 0; k < n; ++k) iq.emplace_back(gauss(rng), gauss(rng));
    };
    addNoise(lead(rng));
    double phase = 0.0;
    double carrier = 0.0;
    for (float f : freq) {
        phase += 2.0 * std::numbers::pi * invert * 1200.0 * f / kRate;
        carrier += 2.0 * std::numbers::pi * offsetHz / kRate;
        const double p = phase + carrier;
        iq.emplace_back(static_cast<float>(std::cos(p)) + gauss(rng),
                        static_cast<float>(std::sin(p)) + gauss(rng));
    }
    addNoise(int(0.3 * kRate));
    return iq;
}

struct Result {
    std::vector<RxHeader> headers;
    std::vector<std::string> messages;
    int voice = 0;
    int ends = 0;
};

Result run(const std::vector<std::complex<float>>& iq, double tuneOffsetHz)
{
    Result r;
    IqReceiver::Callbacks cb;
    cb.header = [&](const RxHeader& h) { r.headers.push_back(h); };
    cb.message = [&](const std::string& m) { r.messages.push_back(m); };
    cb.voice = [&](const std::uint8_t*) { ++r.voice; };
    cb.end = [&] { ++r.ends; };
    IqReceiver rx(kRate, cb);
    for (std::size_t i = 0; i < iq.size(); i += 1000)
        rx.process(iq.data() + i, std::min<std::size_t>(1000, iq.size() - i), tuneOffsetHz);
    return r;
}

void checkCase(const char* label, double invert, double freqErrorHz, double noise, unsigned preamble)
{
    std::mt19937 rng(1234);
    const double offset = 37000.0;
    const auto bits = buildTransmission("ArtemisSDR D-STAR RX", 63, preamble);
    const auto iq = modulate(bits, offset + freqErrorHz, invert, rng, noise);
    const Result r = run(iq, offset);
    const bool header = r.headers.size() == 1 && r.headers[0].myCall == "K0KOZ"
        && r.headers[0].suffix == "TEST" && r.headers[0].urCall == "CQCQCQ"
        && r.headers[0].rpt1 == "W4ABC  B" && r.headers[0].rpt2 == "W4ABC  G";
    std::string detail = std::string(label) + ": headers=" + std::to_string(r.headers.size())
        + " voice=" + std::to_string(r.voice) + " msgs=" + std::to_string(r.messages.size())
        + " ends=" + std::to_string(r.ends);
    if (!r.headers.empty())
        detail += " my=" + r.headers[0].myCall + " rpt1=" + r.headers[0].rpt1;
    report((std::string(label) + ": header decoded").c_str(), header, detail);
    report((std::string(label) + ": message decoded").c_str(),
           r.messages.size() == 1 && r.messages[0] == "ArtemisSDR D-STAR RX",
           r.messages.empty() ? "" : "\"" + r.messages[0] + "\"");
    report((std::string(label) + ": all voice frames, one end").c_str(),
           r.voice >= 60 && r.voice <= 63 && r.ends == 1, detail);
}

void checkNoiseOnly()
{
    std::mt19937 rng(99);
    std::normal_distribution<float> gauss(0.0f, 0.5f);
    std::vector<std::complex<float>> iq(static_cast<std::size_t>(10 * kRate));
    for (auto& s : iq) s = {gauss(rng), gauss(rng)};
    const Result r = run(iq, 12000.0);
    report("10 s of noise decodes nothing", r.headers.empty() && r.voice == 0);
}

} // namespace

int main()
{
    checkCase("clean, normal polarity", 1.0, 0.0, 0.02, 128);
    checkCase("inverted polarity", -1.0, 0.0, 0.02, 128);
    checkCase("+250 Hz transmitter error, noisy", 1.0, 250.0, 0.25, 128);
    checkCase("-300 Hz error, minimum 64-bit preamble", 1.0, -300.0, 0.15, 64);
    checkNoiseOnly();
    std::printf(g_failures == 0 ? "ALL PASSED\n" : "%d FAILED\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
