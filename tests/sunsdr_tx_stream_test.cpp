#include "core/backends/sunsdr/SunSdrTxStream.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <vector>

using namespace AetherSDR::sunsdr;

namespace {

void check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::vector<std::complex<float>> tone(double frequencyHz, std::size_t count,
                                      std::size_t offset = 0,
                                      float amplitude = 0.5F)
{
    std::vector<std::complex<float>> result(count);
    for (std::size_t sample = 0; sample < count; ++sample) {
        const double phase = 2.0 * std::numbers::pi * frequencyHz
            * static_cast<double>(offset + sample) / kTxDspOutputRateHz;
        result[sample] = std::polar(amplitude, static_cast<float>(phase));
    }
    return result;
}

std::vector<std::complex<float>> resample(
    std::span<const std::complex<float>> input, std::size_t split)
{
    SunSdrTxResampler resampler;
    std::vector<std::complex<float>> output;
    resampler.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        output.insert(output.end(), packet.begin(), packet.end());
    });
    if (split == 0 || split >= input.size()) {
        resampler.push(input);
    } else {
        resampler.push(input.first(split));
        resampler.push(input.subspan(split));
    }
    return output;
}

double rms(std::span<const std::complex<float>> samples)
{
    double energy = 0.0;
    for (const std::complex<float> sample : samples) {
        energy += std::norm(sample);
    }
    return std::sqrt(energy / static_cast<double>(samples.size()));
}

void checkPacketCodec()
{
    check(quantizeTxSample(1.0F) == 8388607, "positive full scale quantization");
    check(quantizeTxSample(-1.0F) == -8388607, "negative full scale quantization");
    check(quantizeTxSample(2.0F) == 8388607, "positive clipping");
    check(quantizeTxSample(-2.0F) == -8388607, "negative clipping");

    std::array<std::complex<float>, kComplexSamplesPerDatagram> iq{};
    iq[0] = {1.0F, -1.0F};
    const auto packet = encodeTxIq(0x1234, iq);
    check(packet.size() == 1210, "TX IQ packet length");
    check(packet[0] == 0x32 && packet[1] == 0xff
          && packet[2] == 0xfd && packet[3] == 0xff,
          "TX IQ header magic/opcode");
    check(packet[4] == 0xb0 && packet[5] == 0x04,
          "TX IQ payload length");
    check(packet[6] == 0x34 && packet[7] == 0x12
          && packet[8] == 0x02 && packet[9] == 0x01,
          "TX IQ sequence/state header");
    check(packet[10] == 0x01 && packet[11] == 0x00 && packet[12] == 0x80,
          "TX wire stores Q first");
    check(packet[13] == 0xff && packet[14] == 0xff && packet[15] == 0x7f,
          "TX wire stores I second");

    const auto idle = encodeRxIdle(0xabcd);
    check(idle[2] == 0xfe && idle[6] == 0xcd && idle[7] == 0xab
          && idle[8] == 0x01 && idle[9] == 0x00,
          "RX-idle header");
    check(std::all_of(idle.begin() + 10, idle.end(),
                      [](std::uint8_t value) { return value == 0; }),
          "RX-idle payload is zeroized");
}

void checkRateAndContinuity()
{
    const std::vector<std::complex<float>> input = tone(1000.0, 192000);
    SunSdrTxResampler counter;
    counter.push(input);
    check(counter.emittedSamples() >= 39062 && counter.emittedSamples() <= 39063,
          "192 kHz to 39.0625 kHz exact one-second rate");

    const std::vector<std::complex<float>> whole = resample(input, 0);
    const std::vector<std::complex<float>> split = resample(input, 77777);
    check(whole.size() == split.size(), "block split preserves output count");
    double maximumError = 0.0;
    for (std::size_t sample = 0; sample < whole.size(); ++sample) {
        maximumError = std::max(maximumError,
            static_cast<double>(std::abs(whole[sample] - split[sample])));
    }
    check(maximumError < 1.0e-7, "resampling is phase-continuous across blocks");

    SunSdrTxResampler resettable;
    std::vector<std::complex<float>> first;
    std::vector<std::complex<float>> second;
    resettable.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        first.insert(first.end(), packet.begin(), packet.end());
    });
    resettable.push(input);
    resettable.reset();
    resettable.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        second.insert(second.end(), packet.begin(), packet.end());
    });
    resettable.push(input);
    check(first == second, "session reset removes prior phase/history");
}

void checkAntiAliasAndFilterWidth()
{
    const std::vector<std::complex<float>> passInput = tone(1000.0, 96000);
    const std::vector<std::complex<float>> stopInput = tone(30000.0, 96000);
    const std::vector<std::complex<float>> pass = resample(passInput, 0);
    const std::vector<std::complex<float>> stop = resample(stopInput, 0);
    const std::size_t settle = 400;
    const double passRms = rms(std::span(pass).subspan(settle));
    const double stopRms = rms(std::span(stop).subspan(settle));
    const double rejectionDb = 20.0 * std::log10(stopRms / passRms);
    check(rejectionDb < -45.0, "out-of-band alias rejection exceeds 45 dB");

    SunSdrTxResampler resampler;
    check(resampler.configureForFilter(-6000.0, 6000.0, true),
          "wide AM filter accepted");
    check(std::abs(resampler.cutoffHz() - 7500.0) < 0.1,
          "anti-alias cutoff follows wide AM filter");
    check(resampler.configureForFilter(300.0, 2700.0, false),
          "narrow SSB filter accepted");
    check(std::abs(resampler.cutoffHz() - 4000.0) < 0.1,
          "narrow mode returns to default cutoff");
    check(!resampler.configureForFilter(3000.0, 100.0, true),
          "reversed filter rejected");
}

void checkLinearOverloadHandling()
{
    const std::vector<std::complex<float>> overloaded =
        tone(1000.0, 96000, 0, 2.0F);
    const std::vector<std::complex<float>> converted = resample(overloaded, 0);
    double peak = 0.0;
    for (const std::complex<float> sample : std::span(converted).subspan(400)) {
        peak = std::max(peak, static_cast<double>(std::abs(sample)));
    }
    check(peak > 1.9 && peak < 2.1,
          "wire-rate converter remains linear above unity");
    check(quantizeTxSample(converted[500].real()) <= 8388607
              && quantizeTxSample(converted[500].real()) >= -8388608,
          "signed-24 quantizer remains the final hard safety bound");
}

void checkVhfOutputProfile()
{
    SunSdrTxResampler resampler;
    resampler.setOutputGain(1.0 / 0.634, true);
    std::vector<std::complex<float>> output;
    resampler.setPacketHandler([&](std::span<const std::complex<float>> packet) {
        output.insert(output.end(), packet.begin(), packet.end());
    });
    const std::vector<std::complex<float>> input = tone(1000.0, 96000, 0, 0.634F);
    resampler.push(input);
    double peak = 0.0;
    for (const std::complex<float> sample : std::span(output).subspan(400)) {
        peak = std::max(peak, static_cast<double>(std::abs(sample)));
    }
    check(peak > 0.97 && peak <= 1.0,
          "VHF calibration reaches the smooth full-scale envelope without clipping");
}

void checkMonotonicPacingAndBounds()
{
    SunSdrTxPacketPacer pacer;
    SunSdrTxPacketPacer::Packet packet{};
    packet.fill({0.25F, -0.5F});
    const auto start = SunSdrTxPacketPacer::Clock::now();
    pacer.start(start);
    check(pacer.enqueue(packet), "pacer accepts first packet");

    SunSdrTxPacketPacer::Datagram datagram{};
    check(pacer.takeDue(start, datagram), "first packet is due at session epoch");
    check(datagram.at(6) == 0 && datagram.at(7) == 0,
          "pacer starts sequence at zero");
    check(!pacer.takeDue(start, datagram), "same instant cannot emit twice");

    const auto onePeriod = std::chrono::duration_cast<SunSdrTxPacketPacer::Clock::duration>(
        std::chrono::duration<double>(200.0 / kTxWireRateHz));
    check(!pacer.takeDue(start + onePeriod, datagram),
          "empty due interval records underrun rather than fabricating IQ");
    check(pacer.underruns() == 1, "pacer counts underrun");

    for (std::size_t index = 0;
         index < SunSdrTxPacketPacer::kMaximumQueuedPackets; ++index) {
        check(pacer.enqueue(packet), "bounded FIFO accepts capacity");
    }
    check(!pacer.enqueue(packet), "bounded FIFO rejects overrun");
    check(pacer.overruns() == 1, "pacer counts overrun");

    pacer.reset();
    check(pacer.queuedPackets() == 0 && pacer.nextSequence() == 0
              && pacer.underruns() == 0 && pacer.overruns() == 0,
          "session reset flushes queue, sequence, and counters");
}

void checkLateDeadlineResynchronization()
{
    constexpr std::int64_t period = 5120;
    const TxDeadlineAdvance onTime = advanceTxDeadline(10'000, 10'100, period);
    check(onTime.nextTarget == 15'120 && !onTime.resynchronized,
          "on-time TX pacing retains the absolute schedule");

    const TxDeadlineAdvance slightlyLate = advanceTxDeadline(
        10'000, 15'200, period);
    check(slightlyLate.nextTarget == 15'120 && !slightlyLate.resynchronized,
          "sub-period lateness does not introduce clock drift");

    const TxDeadlineAdvance stalled = advanceTxDeadline(
        10'000, 21'000, period);
    check(stalled.nextTarget == 26'120 && stalled.resynchronized,
          "multi-period stall restarts pacing instead of catch-up bursts");
}

} // namespace

int main()
{
    checkPacketCodec();
    checkRateAndContinuity();
    checkAntiAliasAndFilterWidth();
    checkLinearOverloadHandling();
    checkVhfOutputProfile();
    checkMonotonicPacingAndBounds();
    checkLateDeadlineResynchronization();
    std::cout << "SunSDR TX stream tests passed\n";
    return 0;
}
