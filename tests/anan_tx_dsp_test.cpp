// anan_tx_dsp_test — the WDSP TXA chain that feeds the ANAN DUC: 48 kHz mono
// mic in, 192 kHz IQ out in 240-sample packets; sideband placement, level,
// peak guard, session discipline and mode parsing.

#include "core/backends/anan/AnanTxDsp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <span>
#include <string>
#include <vector>

using namespace AetherSDR::anan;

namespace {

int g_failed = 0;

void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) ++g_failed;
}

double toneMagnitude(std::span<const std::complex<float>> iq, double frequencyHz)
{
    std::complex<double> projection{};
    for (std::size_t sample = 0; sample < iq.size(); ++sample) {
        const double phase = -2.0 * std::numbers::pi * frequencyHz
            * static_cast<double>(sample) / AnanTxDsp::kOutputRateHz;
        projection += static_cast<std::complex<double>>(iq[sample]) * std::polar(1.0, phase);
    }
    return std::abs(projection) / static_cast<double>(iq.size());
}

struct Rendered {
    std::vector<std::complex<float>> iq;
    std::size_t packets = 0;
    double micPeakDbfs = -140.0;
    double iqPeakDbfs = -140.0;
    std::uint64_t blocks = 0;
};

Rendered render(AnanTxMode mode, double audioToneHz, int blocks, std::string* error,
                double amplitude = 0.1)
{
    Rendered out;
    AnanTxDsp dsp;
    if (!dsp.configure(mode, AnanTxDsp::defaultFilter(mode), error)) {
        return out;
    }
    dsp.setPacketHandler([&](const DucPacket& packet) {
        out.iq.insert(out.iq.end(), packet.begin(), packet.end());
        ++out.packets;
    });
    if (!dsp.beginSession()) {
        *error = "could not begin TX DSP session";
        return out;
    }
    std::array<float, AnanTxDsp::kInputSamples> mic{};
    std::size_t offset = 0;
    for (int block = 0; block < blocks; ++block) {
        for (std::size_t n = 0; n < mic.size(); ++n) {
            const double t = static_cast<double>(offset + n) / AnanTxDsp::kInputRateHz;
            mic[n] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * audioToneHz * t));
        }
        offset += mic.size();
        if (!dsp.processMicrophone(mic)) {
            *error = "processMicrophone failed";
            return out;
        }
    }
    out.micPeakDbfs = dsp.microphonePeakDbfs();
    out.iqPeakDbfs = dsp.iqPeakDbfs();
    out.blocks = dsp.processedBlocks();
    dsp.endSession();
    return out;
}

} // namespace

int main()
{
    std::string error;

    // ---- USB: a 1 kHz tone lands at +1 kHz, nothing at -1 kHz ----
    {
        const Rendered r = render(AnanTxMode::Usb, 1000.0, 3000, &error);
        check(error.empty(), error.empty() ? "USB renders" : error.c_str());
        check(r.packets > 0 && r.iq.size() == r.packets * kDucSamplesPerPacket,
              "output arrives as whole 240-sample packets");
        // 3000 blocks x 64 samples at 48 kHz = 4 s; 4 s x 192 kHz = 768000 samples
        // = 3200 packets exactly.
        check(r.packets == 3200, "4 s of microphone becomes 3200 DUC packets (192 kHz / 240)");
        const std::size_t tail = r.iq.size() / 2;
        const std::span<const std::complex<float>> settled(r.iq.data() + tail, r.iq.size() - tail);
        // WDSP TXA convention (the same one sunsdr_tx_dsp_test pins): a USB
        // tone projects at -f under exp(-j 2 pi f t). Thetis and deskhpsdr
        // hand this I,Q to the Protocol 2 DUC unchanged, and this backend
        // does the same, so the on-air sideband is confirmed in T4.
        const double wanted = toneMagnitude(settled, -1000.0);
        const double mirror = toneMagnitude(settled, 1000.0);
        std::cout << "USB wanted " << 20.0 * std::log10(wanted + 1e-12) << " dBFS, mirror "
                  << 20.0 * std::log10(mirror + 1e-12) << " dBFS, IQ peak " << r.iqPeakDbfs << '\n';
        check(wanted > 0.05, "USB tone present on the WDSP upper side");
        check(mirror < wanted * 0.01, "USB opposite sideband at least 40 dB down");
        check(r.iqPeakDbfs <= 0.1, "IQ never exceeds full scale");
    }

    // ---- LSB mirrors it ----
    {
        const Rendered r = render(AnanTxMode::Lsb, 1000.0, 3000, &error);
        check(error.empty(), "LSB renders");
        const std::size_t tail = r.iq.size() / 2;
        const std::span<const std::complex<float>> settled(r.iq.data() + tail, r.iq.size() - tail);
        const double wanted = toneMagnitude(settled, 1000.0);
        const double mirror = toneMagnitude(settled, -1000.0);
        check(wanted > 0.05 && mirror < wanted * 0.01, "LSB tone mirrors USB, opposite sideband suppressed");
    }

    // ---- the input peak guard: a hot mic does not clip TXA's input ----
    {
        const Rendered r = render(AnanTxMode::Usb, 700.0, 1500, &error, 2.0);
        check(error.empty(), "hot microphone renders");
        check(r.micPeakDbfs <= 20.0 * std::log10(0.86), "peak guard holds the TXA input at or under 0.85");
        check(r.iqPeakDbfs <= 0.1, "hot microphone still never exceeds full scale on the DUC");
    }

    // ---- session discipline ----
    {
        AnanTxDsp dsp;
        check(!dsp.configured() && !dsp.sessionActive(), "fresh DSP is unconfigured");
        std::array<float, AnanTxDsp::kInputSamples> mic{};
        check(!dsp.processMicrophone(mic) && dsp.errors() == 1, "processing before configure is an error");
        check(dsp.configure(AnanTxMode::Usb, AnanTxDsp::defaultFilter(AnanTxMode::Usb), &error), "configures");
        check(!dsp.processMicrophone(mic) && dsp.errors() == 2, "processing outside a session is an error");
        check(dsp.beginSession() && dsp.sessionActive(), "session begins");
        check(dsp.processMicrophone(mic) && dsp.processedBlocks() == 1, "processing inside a session works");
        check(!dsp.setMode(AnanTxMode::Lsb, AnanTxDsp::defaultFilter(AnanTxMode::Lsb)),
              "mode change refused while a session is active");
        dsp.endSession();
        check(!dsp.sessionActive() && dsp.setMode(AnanTxMode::Lsb, AnanTxDsp::defaultFilter(AnanTxMode::Lsb)),
              "mode change accepted between sessions");
        check(dsp.setMicrophoneGain(2.0) && !dsp.setMicrophoneGain(-1.0), "mic gain validates");
        std::array<float, 10> wrong{};
        check(dsp.beginSession() && !dsp.processMicrophone(wrong), "wrong block size refused");
    }

    // ---- mode parsing ----
    {
        AnanTxMode mode{};
        check(AnanTxDsp::parseMode("lsb", mode) && mode == AnanTxMode::Lsb, "parse lsb");
        check(AnanTxDsp::parseMode("USB", mode) && mode == AnanTxMode::Usb, "parse USB");
        check(AnanTxDsp::parseMode("CW", mode) && mode == AnanTxMode::Cwu, "parse CW as CWU");
        check(AnanTxDsp::parseMode("SAM", mode) && mode == AnanTxMode::Am, "parse SAM as AM transmit");
        check(AnanTxDsp::parseMode("FM", mode) && mode == AnanTxMode::Nfm, "parse FM");
        check(!AnanTxDsp::parseMode("WFM", mode), "WFM is receive-only");
    }

    std::cout << (g_failed == 0 ? "anan_tx_dsp_test: all checks passed" : "anan_tx_dsp_test: FAILED") << '\n';
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
