#pragma once

#include "SunSdrProtocol.h"

#include <array>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>

namespace AetherSDR::sunsdr {

inline constexpr double kTxDspOutputRateHz = 192000.0;
inline constexpr double kTxWireRateHz = 39062.5;
inline constexpr std::uint8_t kTxIqOpcode = 0xfd;
inline constexpr std::uint8_t kRxIdleOpcode = 0xfe;

[[nodiscard]] std::int32_t quantizeTxSample(float sample) noexcept;
[[nodiscard]] std::array<std::uint8_t, kIqDatagramBytes> encodeTxIq(
    std::uint16_t sequence,
    std::span<const std::complex<float>, kComplexSamplesPerDatagram> iq) noexcept;
[[nodiscard]] std::array<std::uint8_t, kIqDatagramBytes> encodeRxIdle(
    std::uint16_t sequence) noexcept;

struct TxDeadlineAdvance {
    std::int64_t nextTarget = 0;
    bool resynchronized = false;
};

// Advance an absolute packet schedule. If execution is already more than one
// complete packet late, restart from now instead of emitting catch-up bursts.
[[nodiscard]] TxDeadlineAdvance advanceTxDeadline(
    std::int64_t previousTarget, std::int64_t now,
    std::int64_t ticksPerPacket) noexcept;

class SunSdrTxResampler final {
public:
    static constexpr std::size_t kFilterTaps = 257;
    static constexpr double kDefaultCutoffHz = 4000.0;
    static constexpr double kTransitionGuardHz = 1500.0;
    static constexpr double kMaximumCutoffHz = 12000.0;
    using Packet = std::array<std::complex<float>, kComplexSamplesPerDatagram>;
    using PacketHandler = std::function<void(std::span<const std::complex<float>>) >;

    SunSdrTxResampler();

    void setPacketHandler(PacketHandler handler);
    bool configureForFilter(double lowHz, double highHz, bool wideMode);
    void setOutputGain(double gain, bool softLimit) noexcept;
    void push(std::span<const std::complex<float>> iq);
    void reset() noexcept;

    [[nodiscard]] double cutoffHz() const noexcept;
    [[nodiscard]] std::size_t emittedSamples() const noexcept;
    [[nodiscard]] std::size_t stagedSamples() const noexcept;

private:
    void design(double cutoffHz);
    [[nodiscard]] std::complex<double> convolve() const noexcept;
    void emitSample(std::complex<double> sample);

    std::array<double, kFilterTaps> m_coefficients{};
    std::array<std::complex<double>, kFilterTaps> m_history{};
    std::size_t m_historyPosition = 0;
    double m_cutoffHz = kDefaultCutoffHz;
    double m_samplesUntilOutput = kTxDspOutputRateHz / kTxWireRateHz;
    bool m_hasInput = false;
    bool m_hasPreviousFiltered = false;
    std::complex<double> m_previousFiltered{};
    Packet m_packet{};
    std::size_t m_packetFill = 0;
    std::size_t m_emittedSamples = 0;
    double m_outputGain = 1.0;
    bool m_softLimit = false;
    PacketHandler m_handler;
};

class SunSdrTxPacketPacer final {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Packet = SunSdrTxResampler::Packet;
    using Datagram = std::array<std::uint8_t, kIqDatagramBytes>;
    static constexpr std::size_t kMaximumQueuedPackets = 8;

    void start(TimePoint now) noexcept;
    [[nodiscard]] bool enqueue(const Packet& packet);
    [[nodiscard]] bool takeDue(TimePoint now, Datagram& datagram) noexcept;
    void reset() noexcept;

    [[nodiscard]] std::size_t queuedPackets() const noexcept;
    [[nodiscard]] std::uint64_t underruns() const noexcept;
    [[nodiscard]] std::uint64_t overruns() const noexcept;
    [[nodiscard]] std::uint16_t nextSequence() const noexcept;

private:
    static constexpr std::chrono::duration<double> kPacketPeriod{
        static_cast<double>(kComplexSamplesPerDatagram) / kTxWireRateHz};

    std::deque<Packet> m_queue;
    TimePoint m_nextDeadline{};
    std::uint16_t m_sequence = 0;
    std::uint64_t m_underruns = 0;
    std::uint64_t m_overruns = 0;
    bool m_started = false;
};

} // namespace AetherSDR::sunsdr
