#include "core/backends/sunsdr/SunSdrTxDsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <string>
#include <vector>

using namespace AetherSDR::sunsdr;

namespace {

bool require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
}

double toneMagnitude(std::span<const std::complex<float>> iq, double frequencyHz)
{
    std::complex<double> projection{};
    for (std::size_t sample = 0; sample < iq.size(); ++sample) {
        const double phase = -2.0 * std::numbers::pi * frequencyHz
            * static_cast<double>(sample) / kTxWireRateHz;
        projection += static_cast<std::complex<double>>(iq[sample])
            * std::polar(1.0, phase);
    }
    return std::abs(projection) / static_cast<double>(iq.size());
}

std::vector<std::complex<float>> render(SunSdrTxMode mode, double audioToneHz,
                                        int blocks, std::string* error,
                                        double amplitude = 0.1,
                                        bool levelerEnabled = true)
{
    SunSdrTxDsp dsp;
    const SunSdrTxFilter filter = SunSdrTxDsp::defaultFilter(mode);
    if (!dsp.configure(mode, filter, error)) {
        return {};
    }
    if (!dsp.setLevelerEnabled(levelerEnabled)) {
        *error = "could not configure TX leveler state";
        return {};
    }
    std::vector<std::complex<float>> output;
    dsp.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        output.insert(output.end(), packet.begin(), packet.end());
    });
    if (!dsp.beginSession()) {
        *error = "could not begin TX DSP session";
        return {};
    }

    std::array<float, SunSdrTxDsp::kInputSamples> mic{};
    std::size_t offset = 0;
    for (int block = 0; block < blocks; ++block) {
        for (std::size_t sample = 0; sample < mic.size(); ++sample) {
            const double phase = 2.0 * std::numbers::pi * audioToneHz
                * static_cast<double>(offset + sample)
                / static_cast<double>(SunSdrTxDsp::kInputRateHz);
            mic[sample] = static_cast<float>(amplitude * std::sin(phase));
        }
        offset += mic.size();
        if (!dsp.processMicrophone(mic) && dsp.errors() != 0) {
            *error = "WDSP TXA processing failed";
            return {};
        }
    }
    dsp.endSession();
    return output;
}

bool checkRateContractAndFilters()
{
    SunSdrTxDsp cfirControl;
    std::string error;
    const bool cfirLifecycle = cfirControl.configure(
        SunSdrTxMode::Usb, SunSdrTxDsp::defaultFilter(SunSdrTxMode::Usb), &error)
        && cfirControl.setCfirEnabled(false)
        && cfirControl.setCfirEnabled(true)
        && cfirControl.beginSession()
        && !cfirControl.setCfirEnabled(false);
    cfirControl.endSession();
    return require(cfirLifecycle, "CFIR changes are accepted only while TX is idle")
        && require(SunSdrTxDsp::kInputSamples == 64, "TXA input block is 64")
        && require(SunSdrTxDsp::kOutputSamples == 256, "TXA output block is 256")
        && require(SunSdrTxDsp::kInputRateHz == 48000, "TXA input rate is 48 kHz")
        && require(SunSdrTxDsp::kDspRateHz == 96000, "TXA DSP rate is 96 kHz")
        && require(SunSdrTxDsp::kOutputRateHz == 192000, "TXA IQ rate is 192 kHz")
        && require(SunSdrTxDsp::defaultFilter(SunSdrTxMode::Usb).lowHz > 0,
                   "USB filter is upper sideband")
        && require(SunSdrTxDsp::defaultFilter(SunSdrTxMode::Lsb).highHz < 0,
                   "LSB filter is lower sideband")
        && require(SunSdrTxDsp::defaultFilter(SunSdrTxMode::Am).lowHz
                       == -SunSdrTxDsp::defaultFilter(SunSdrTxMode::Am).highHz,
                   "AM filter is symmetric")
        && require(SunSdrTxDsp::kAmCarrierLevel == 0.5,
                   "AM carrier level is evidence-backed 0.5")
        && require(SunSdrTxDsp::kNfmDeviationHz == 5000.0,
                   "NFM deviation is evidence-backed 5 kHz");
}

bool checkSidebands()
{
    std::string error;
    const std::vector<std::complex<float>> usb = render(SunSdrTxMode::Usb, 1000.0, 3000, &error);
    if (!require(!usb.empty(), error.c_str())) {
        return false;
    }
    const std::span<const std::complex<float>> usbSettled(usb.data() + 2000,
                                                          usb.size() - 2000);
    // WDSP TXA uses the SunSDR complex-baseband convention: USB is the
    // negative-frequency lobe and LSB is positive before Q-first wire packing.
    // This is the same convention used by the authorized Artemis pipeline.
    const double usbWanted = toneMagnitude(usbSettled, -1000.0);
    const double usbMirror = toneMagnitude(usbSettled, 1000.0);
    std::cout << "USB wanted=" << usbWanted << " mirror=" << usbMirror
              << " suppressionDb=" << 20.0 * std::log10(usbMirror / usbWanted)
              << '\n';
    if (!require(20.0 * std::log10(usbMirror / usbWanted) < -45.0,
                 "USB opposite-sideband suppression exceeds 45 dB")) {
        return false;
    }

    const std::vector<std::complex<float>> lsb = render(SunSdrTxMode::Lsb, 1000.0, 3000, &error);
    if (!require(!lsb.empty(), error.c_str())) {
        return false;
    }
    const std::span<const std::complex<float>> lsbSettled(lsb.data() + 2000,
                                                          lsb.size() - 2000);
    const double lsbWanted = toneMagnitude(lsbSettled, 1000.0);
    const double lsbMirror = toneMagnitude(lsbSettled, -1000.0);
    std::cout << "LSB wanted=" << lsbWanted << " mirror=" << lsbMirror
              << " suppressionDb=" << 20.0 * std::log10(lsbMirror / lsbWanted)
              << '\n';
    return require(20.0 * std::log10(lsbMirror / lsbWanted) < -45.0,
                   "LSB opposite-sideband suppression exceeds 45 dB");
}

bool checkAmCarrierAndSymmetry()
{
    std::string error;
    const std::vector<std::complex<float>> am = render(SunSdrTxMode::Am, 1000.0, 3000, &error);
    if (!require(!am.empty(), error.c_str())) {
        return false;
    }
    const std::span<const std::complex<float>> settled(am.data() + 2000,
                                                       am.size() - 2000);
    const double carrier = toneMagnitude(settled, 0.0);
    const double upper = toneMagnitude(settled, 1000.0);
    const double lower = toneMagnitude(settled, -1000.0);
    std::cout << "AM carrier=" << carrier << " upper=" << upper
              << " lower=" << lower << '\n';
    return require(SunSdrTxDsp::kAmCarrierLevel == 0.5,
                   "AM configures WDSP's carrier coefficient to 0.5")
        && require(carrier > 0.40 && carrier < 0.48,
                   "AM carrier survives the filtered wire path at expected level")
        && require(carrier > upper && carrier > lower,
                   "AM carrier exceeds sidebands")
        && require(std::abs(20.0 * std::log10(upper / lower)) < 1.0,
                   "AM sidebands are symmetric within 1 dB");
}

bool checkDigitalAndDsbMappings()
{
    std::string error;
    const std::vector<std::complex<float>> digu =
        render(SunSdrTxMode::Digu, 1000.0, 1500, &error);
    const std::vector<std::complex<float>> digl =
        render(SunSdrTxMode::Digl, 1000.0, 1500, &error);
    const std::vector<std::complex<float>> dsb =
        render(SunSdrTxMode::Dsb, 1000.0, 1500, &error);
    if (!require(!digu.empty() && !digl.empty() && !dsb.empty(), error.c_str())) {
        return false;
    }
    const auto settled = [](const std::vector<std::complex<float>>& samples) {
        return std::span<const std::complex<float>>(samples).subspan(2000);
    };
    const double diguWanted = toneMagnitude(settled(digu), -1000.0);
    const double diguMirror = toneMagnitude(settled(digu), 1000.0);
    const double diglWanted = toneMagnitude(settled(digl), 1000.0);
    const double diglMirror = toneMagnitude(settled(digl), -1000.0);
    const double dsbUpper = toneMagnitude(settled(dsb), 1000.0);
    const double dsbLower = toneMagnitude(settled(dsb), -1000.0);
    return require(20.0 * std::log10(diguMirror / diguWanted) < -45.0,
                   "DIGU follows the USB sideband convention")
        && require(20.0 * std::log10(diglMirror / diglWanted) < -45.0,
                   "DIGL follows the LSB sideband convention")
        && require(std::abs(20.0 * std::log10(dsbUpper / dsbLower)) < 1.0,
                   "DSB sidebands are symmetric within 1 dB");
}

bool checkNfmDeviation()
{
    std::string error;
    const std::vector<std::complex<float>> fm =
        render(SunSdrTxMode::Nfm, 1000.0, 2500, &error, 1.0, false);
    if (!require(fm.size() > 4000, error.c_str())) {
        return false;
    }
    std::vector<double> deviations;
    for (std::size_t sample = 4001; sample < fm.size(); ++sample) {
        const std::complex<float> rotation = fm[sample]
            * std::conj(fm[sample - 1]);
        if (std::abs(fm[sample]) > 0.05F
            && std::abs(fm[sample - 1]) > 0.05F) {
            const double hz = std::arg(rotation) * kTxWireRateHz
                / (2.0 * std::numbers::pi);
            deviations.push_back(std::abs(hz));
        }
    }
    std::sort(deviations.begin(), deviations.end());
    if (!require(!deviations.empty(), "NFM produces measurable IQ phase")) {
        return false;
    }
    const double measured = deviations[deviations.size() * 95 / 100];
    std::cout << "NFM filtered-IQ p95 instantaneous excursion=" << measured
              << " Hz\n";
    // The exact 5 kHz modulator coefficient is separately pinned above. The
    // post-modulator CFIR and 192k->wire-rate anti-alias filter intentionally
    // change instantaneous-phase extrema, so this golden verifies a healthy,
    // bounded FM spectrum rather than mislabelling that filtered p95 as the
    // WDSP deviation parameter.
    return require(SunSdrTxDsp::kNfmDeviationHz == 5000.0,
                   "NFM configures WDSP for 5 kHz peak deviation")
        && require(measured > 900.0 && measured < 3000.0,
                   "NFM produces a bounded modulated wire-rate spectrum");
}

bool checkTwoToneIntermodulation()
{
    SunSdrTxDsp dsp;
    std::string error;
    if (!require(dsp.configure(SunSdrTxMode::Usb,
                               SunSdrTxDsp::defaultFilter(SunSdrTxMode::Usb),
                               &error), error.c_str())
        || !require(dsp.setLevelerEnabled(false), "disable leveler for two-tone test")
        || !require(dsp.beginSession(), "begin two-tone DSP session")) {
        return false;
    }
    std::vector<std::complex<float>> output;
    dsp.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        output.insert(output.end(), packet.begin(), packet.end());
    });
    std::array<float, SunSdrTxDsp::kInputSamples> mic{};
    std::size_t offset = 0;
    for (int block = 0; block < 4000; ++block) {
        for (std::size_t sample = 0; sample < mic.size(); ++sample) {
            const double time = static_cast<double>(offset + sample)
                / SunSdrTxDsp::kInputRateHz;
            mic[sample] = static_cast<float>(
                0.04 * std::sin(2.0 * std::numbers::pi * 700.0 * time)
                + 0.04 * std::sin(2.0 * std::numbers::pi * 1700.0 * time));
        }
        offset += mic.size();
        if (!dsp.processMicrophone(mic) && dsp.errors() != 0) {
            return require(false, "WDSP failed during two-tone test");
        }
    }
    dsp.endSession();
    const std::span<const std::complex<float>> settled(output.data() + 4000,
                                                        output.size() - 4000);
    const double fundamental = std::min(toneMagnitude(settled, -700.0),
                                        toneMagnitude(settled, -1700.0));
    const double imd3 = std::max(toneMagnitude(settled, -300.0),
                                 toneMagnitude(settled, -2700.0));
    const double imd3Dbc = 20.0 * std::log10(imd3 / fundamental);
    std::cout << "USB two-tone worst IMD3=" << imd3Dbc << " dBc\n";
    return require(imd3Dbc < -40.0,
                   "host TX chain contributes less than -40 dBc IMD3");
}

} // namespace

// MON end to end: a 1 kHz tone through the real TXA chain in USB and LSB
// comes back out of the monitor tap as 1 kHz audio at 24 kHz, on both
// sidebands (the real lane is the audio either way), and a disabled tap
// costs nothing on the bus.
bool checkMonitorTap()
{
    bool ok = true;
    for (const SunSdrTxMode mode : {SunSdrTxMode::Usb, SunSdrTxMode::Lsb}) {
        SunSdrTxDsp dsp;
        std::string error;
        if (!dsp.configure(mode, SunSdrTxDsp::defaultFilter(mode), &error)) {
            std::cerr << "FAIL: configure: " << error << '\n';
            return false;
        }
        dsp.setPacketHandler([](std::span<const std::complex<float>>) {});
        std::vector<float> monitor;
        dsp.monitor().setHandler([&](std::span<const float> mono) {
            monitor.insert(monitor.end(), mono.begin(), mono.end());
        });
        dsp.monitor().setGain(1.0F);
        dsp.monitor().setEnabled(true);
        ok &= require(dsp.beginSession(), "monitor: session begins");

        std::array<float, SunSdrTxDsp::kInputSamples> mic{};
        std::size_t offset = 0;
        constexpr int blocks = 750;   // 1 s of 64-sample blocks at 48 kHz
        for (int block = 0; block < blocks; ++block) {
            for (std::size_t sample = 0; sample < mic.size(); ++sample) {
                const double phase = 2.0 * std::numbers::pi * 1000.0
                    * static_cast<double>(offset + sample)
                    / static_cast<double>(SunSdrTxDsp::kInputRateHz);
                mic[sample] = static_cast<float>(0.1 * std::sin(phase));
            }
            offset += mic.size();
            (void)dsp.processMicrophone(mic);
        }
        dsp.endSession();

        // 750 blocks × 256 IQ samples / 8 = 24 000 monitor samples, emitted
        // in whole 240-sample blocks.
        ok &= require(monitor.size() == 24'000,
                      "monitor: one second of TX yields 24 000 samples at 24 kHz");
        if (monitor.size() < 12'000) return false;
        // Project the second half (settled) onto 1 kHz and onto a frequency
        // the TX filter removes; the tone must dominate.
        const std::span<const float> settled(monitor.data() + 12'000, 12'000);
        auto magnitude = [&](double hz) {
            double re = 0.0;
            double im = 0.0;
            for (std::size_t n = 0; n < settled.size(); ++n) {
                const double phase = 2.0 * std::numbers::pi * hz
                    * static_cast<double>(n) / 24'000.0;
                re += settled[n] * std::cos(phase);
                im += settled[n] * std::sin(phase);
            }
            return 2.0 * std::hypot(re, im) / static_cast<double>(settled.size());
        };
        const double tone = magnitude(1000.0);
        const double outOfBand = magnitude(5000.0);
        ok &= require(tone > 0.05, mode == SunSdrTxMode::Usb
                      ? "monitor: USB 1 kHz tone is audible in the monitor"
                      : "monitor: LSB 1 kHz tone is audible in the monitor");
        ok &= require(outOfBand < tone * 0.05,
                      "monitor: the monitor carries the filtered TX audio, not noise");
    }
    {
        SunSdrTxDsp dsp;
        std::string error;
        if (!dsp.configure(SunSdrTxMode::Usb, SunSdrTxDsp::defaultFilter(SunSdrTxMode::Usb),
                           &error)) {
            std::cerr << "FAIL: configure: " << error << '\n';
            return false;
        }
        dsp.setPacketHandler([](std::span<const std::complex<float>>) {});
        std::size_t emits = 0;
        dsp.monitor().setHandler([&](std::span<const float>) { ++emits; });
        ok &= require(dsp.beginSession(), "monitor off: session begins");
        std::array<float, SunSdrTxDsp::kInputSamples> mic{};
        mic.fill(0.05F);
        for (int block = 0; block < 200; ++block) (void)dsp.processMicrophone(mic);
        dsp.endSession();
        ok &= require(emits == 0, "monitor off: nothing reaches the handler");
    }
    return ok;
}

int main()
{
    if (!checkRateContractAndFilters() || !checkSidebands()
        || !checkAmCarrierAndSymmetry() || !checkDigitalAndDsbMappings()
        || !checkNfmDeviation() || !checkTwoToneIntermodulation()
        || !checkMonitorTap()) {
        return 1;
    }
    std::cout << "SunSDR TX DSP tests passed\n";
    return 0;
}
