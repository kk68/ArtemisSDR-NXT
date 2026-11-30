#include "SunSdrTxStream.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace AetherSDR::sunsdr {
namespace {

void putS24(std::span<std::uint8_t> output, std::size_t offset,
            std::int32_t value) noexcept
{
    const std::uint32_t bits = static_cast<std::uint32_t>(value);
    output[offset] = static_cast<std::uint8_t>(bits);
    output[offset + 1] = static_cast<std::uint8_t>(bits >> 8);
    output[offset + 2] = static_cast<std::uint8_t>(bits >> 16);
}

void writeIqHeader(std::span<std::uint8_t> output, std::uint8_t opcode,
                   std::uint16_t sequence, std::uint8_t byte8,
                   std::uint8_t byte9) noexcept
{
    output[0] = 0x32;
    output[1] = 0xff;
    output[2] = opcode;
    output[3] = 0xff;
    output[4] = 0xb0;
    output[5] = 0x04;
    output[6] = static_cast<std::uint8_t>(sequence);
    output[7] = static_cast<std::uint8_t>(sequence >> 8);
    output[8] = byte8;
    output[9] = byte9;
}

} // namespace

std::int32_t quantizeTxSample(float sample) noexcept
{
    constexpr double maximum = 8388607.0;
    if (!std::isfinite(sample)) {
        return 0;
    }
    const double clamped = std::clamp(static_cast<double>(sample), -1.0, 1.0);
    const double scaled = clamped * maximum;
    const double rounded = scaled >= 0.0 ? std::floor(scaled + 0.5)
                                         : std::ceil(scaled - 0.5);
    return static_cast<std::int32_t>(std::clamp(rounded, -8388608.0, maximum));
}

std::array<std::uint8_t, kIqDatagramBytes> encodeTxIq(
    std::uint16_t sequence,
    std::span<const std::complex<float>, kComplexSamplesPerDatagram> iq) noexcept
{
    std::array<std::uint8_t, kIqDatagramBytes> result{};
    writeIqHeader(result, kTxIqOpcode, sequence, 0x02, 0x01);
    for (std::size_t sample = 0; sample < iq.size(); ++sample) {
        const std::size_t offset = kIqHeaderBytes + sample * 6;
        // Q-first on the SunSDR wire; WDSP and this API are I,Q.
        putS24(result, offset, quantizeTxSample(iq[sample].imag()));
        putS24(result, offset + 3, quantizeTxSample(iq[sample].real()));
    }
    return result;
}

std::array<std::uint8_t, kIqDatagramBytes> encodeRxIdle(
    std::uint16_t sequence) noexcept
{
    std::array<std::uint8_t, kIqDatagramBytes> result{};
    writeIqHeader(result, kRxIdleOpcode, sequence, 0x01, 0x00);
    return result;
}

TxDeadlineAdvance advanceTxDeadline(std::int64_t previousTarget,
                                    std::int64_t now,
                                    std::int64_t ticksPerPacket) noexcept
{
    if (ticksPerPacket <= 0) {
        return {previousTarget, false};
    }
    std::int64_t nextTarget = previousTarget + ticksPerPacket;
    if (now - nextTarget > ticksPerPacket) {
        nextTarget = now + ticksPerPacket;
        return {nextTarget, true};
    }
    return {nextTarget, false};
}

SunSdrTxResampler::SunSdrTxResampler()
{
    design(kDefaultCutoffHz);
}

void SunSdrTxResampler::setPacketHandler(PacketHandler handler)
{
    m_handler = std::move(handler);
}

bool SunSdrTxResampler::configureForFilter(double lowHz, double highHz,
                                           bool wideMode)
{
    if (!std::isfinite(lowHz) || !std::isfinite(highHz) || lowHz >= highHz) {
        return false;
    }
    const double requestedEdge = std::max(std::abs(lowHz), std::abs(highHz));
    const double cutoff = wideMode && requestedEdge > kDefaultCutoffHz
        ? std::clamp(requestedEdge + kTransitionGuardHz,
                     kDefaultCutoffHz, kMaximumCutoffHz)
        : kDefaultCutoffHz;
    if (std::abs(cutoff - m_cutoffHz) >= 0.5) {
        design(cutoff);
    }
    return true;
}

void SunSdrTxResampler::setOutputGain(double gain, bool softLimit) noexcept
{
    m_outputGain = std::isfinite(gain) ? std::max(0.0, gain) : 1.0;
    m_softLimit = softLimit;
}

void SunSdrTxResampler::design(double cutoffHz)
{
    const double center = static_cast<double>(kFilterTaps - 1) / 2.0;
    double sum = 0.0;
    for (std::size_t tap = 0; tap < kFilterTaps; ++tap) {
        const double distance = static_cast<double>(tap) - center;
        const double normalizedCutoff = cutoffHz / kTxDspOutputRateHz;
        const double sinc = distance == 0.0
            ? 2.0 * normalizedCutoff
            : std::sin(2.0 * std::numbers::pi * normalizedCutoff * distance)
                / (std::numbers::pi * distance);
        const double window = 0.54 - 0.46 * std::cos(
            2.0 * std::numbers::pi * static_cast<double>(tap)
            / static_cast<double>(kFilterTaps - 1));
        m_coefficients[tap] = sinc * window;
        sum += m_coefficients[tap];
    }
    for (double& coefficient : m_coefficients) {
        coefficient /= sum;
    }
    m_cutoffHz = cutoffHz;
}

void SunSdrTxResampler::push(std::span<const std::complex<float>> iq)
{
    constexpr double step = kTxDspOutputRateHz / kTxWireRateHz;
    for (const std::complex<float> input : iq) {
        // Match ArtemisSDR-Next: the wire-rate converter is strictly linear.
        // Peak protection belongs before WDSP TXA; nonlinear IQ limiting here
        // creates intermodulation products after ALC and CFIR can correct them.
        m_history[m_historyPosition] = input;
        m_historyPosition = (m_historyPosition + 1) % kFilterTaps;
        if (!m_hasInput) {
            m_hasInput = true;
            continue;
        }

        m_samplesUntilOutput -= 1.0;
        if (m_samplesUntilOutput <= 0.0) {
            const std::complex<double> filtered = convolve();
            const double fraction = std::clamp(1.0 + m_samplesUntilOutput, 0.0, 1.0);
            const std::complex<double> previous = m_hasPreviousFiltered
                ? m_previousFiltered : filtered;
            emitSample(previous + fraction * (filtered - previous));
            m_samplesUntilOutput += step;
            m_hasPreviousFiltered = false;
        } else if (m_samplesUntilOutput <= 1.0) {
            m_previousFiltered = convolve();
            m_hasPreviousFiltered = true;
        }
    }
}

std::complex<double> SunSdrTxResampler::convolve() const noexcept
{
    std::complex<double> filtered{};
    std::size_t position = m_historyPosition;
    for (std::size_t tap = 0; tap < kFilterTaps; ++tap) {
        filtered += m_coefficients[tap] * m_history[position];
        position = (position + 1) % kFilterTaps;
    }
    return filtered;
}

void SunSdrTxResampler::emitSample(std::complex<double> sample)
{
    sample *= m_outputGain;
    if (m_softLimit) {
        constexpr double threshold = 0.97;
        constexpr double range = 1.0 - threshold;
        const double magnitude = std::abs(sample);
        if (magnitude > threshold) {
            const double limited = std::min(
                1.0, threshold + range * std::tanh((magnitude - threshold) / range));
            sample *= limited / magnitude;
        }
    }
    m_packet[m_packetFill++] = {static_cast<float>(sample.real()),
                                static_cast<float>(sample.imag())};
    ++m_emittedSamples;
    if (m_packetFill == m_packet.size()) {
        if (m_handler) {
            m_handler(m_packet);
        }
        m_packetFill = 0;
    }
}

void SunSdrTxResampler::reset() noexcept
{
    m_history.fill({});
    m_historyPosition = 0;
    m_samplesUntilOutput = kTxDspOutputRateHz / kTxWireRateHz;
    m_hasInput = false;
    m_hasPreviousFiltered = false;
    m_previousFiltered = {};
    m_packet.fill({});
    m_packetFill = 0;
    m_emittedSamples = 0;
}

double SunSdrTxResampler::cutoffHz() const noexcept { return m_cutoffHz; }
std::size_t SunSdrTxResampler::emittedSamples() const noexcept { return m_emittedSamples; }
std::size_t SunSdrTxResampler::stagedSamples() const noexcept { return m_packetFill; }

void SunSdrTxPacketPacer::start(TimePoint now) noexcept
{
    m_nextDeadline = now;
    m_started = true;
}

bool SunSdrTxPacketPacer::enqueue(const Packet& packet)
{
    if (m_queue.size() >= kMaximumQueuedPackets) {
        ++m_overruns;
        return false;
    }
    m_queue.push_back(packet);
    return true;
}

bool SunSdrTxPacketPacer::takeDue(TimePoint now, Datagram& datagram) noexcept
{
    if (!m_started || now < m_nextDeadline) {
        return false;
    }

    m_nextDeadline += std::chrono::duration_cast<Clock::duration>(kPacketPeriod);
    if (m_queue.empty()) {
        ++m_underruns;
        return false;
    }

    datagram = encodeTxIq(m_sequence++, m_queue.front());
    m_queue.pop_front();
    return true;
}

void SunSdrTxPacketPacer::reset() noexcept
{
    m_queue.clear();
    m_nextDeadline = {};
    m_sequence = 0;
    m_underruns = 0;
    m_overruns = 0;
    m_started = false;
}

std::size_t SunSdrTxPacketPacer::queuedPackets() const noexcept
{
    return m_queue.size();
}

std::uint64_t SunSdrTxPacketPacer::underruns() const noexcept { return m_underruns; }
std::uint64_t SunSdrTxPacketPacer::overruns() const noexcept { return m_overruns; }
std::uint16_t SunSdrTxPacketPacer::nextSequence() const noexcept { return m_sequence; }

} // namespace AetherSDR::sunsdr
