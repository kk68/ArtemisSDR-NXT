// =================================================================
// src/core/backends/anan/AnanTxStream.h  (AetherSunSDR)
// =================================================================
//
// The DUC IQ stream for openHPSDR Protocol 2: 240 complex samples per
// 1444-byte packet to port 1029, DAC rate fixed at 192 kHz, so one packet
// every 1.25 ms (800 packets/s). Three pieces, all socket-free:
//
//   AnanTxPacketizer  — WDSP TXA hands out 256-sample blocks at 192 kHz;
//                       this regroups them into 240-sample packets.
//   AnanTxPacketPacer — a deadline queue: hands out one encoded datagram per
//                       packet period and counts under/overruns. Modelled on
//                       sunsdr::SunSdrTxPacketPacer; the wire facts (packet
//                       size, rate, int24 scaling) come from AnanProtocol.
//   advanceDucDeadline — absolute-schedule advance that restarts from now
//                       when execution is more than a packet late, so a
//                       stall is followed by a gap rather than a burst.
//
// Why a modelled pace rather than "send when the DSP produces": the radio's
// DUC FIFO is shallow; bursting a whole DSP block gives a pulsed carrier and
// starving it gives silence (docs/anan/PROTOCOL_LEDGER.md "TX pacing").
//
// AetherSunSDR-original, shaped after sunsdr::SunSdrTxStream.
//
// Modification history (AetherSunSDR):
//   2026-09-14 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. Phase A4/T0.
// =================================================================

#pragma once

#include "core/backends/anan/AnanProtocol.h"

#include <array>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>

namespace AetherSDR::anan {

inline constexpr int kDucRateHz = 192'000;
using DucPacket = std::array<std::complex<float>, kDucSamplesPerPacket>;
using DucDatagram = std::array<std::uint8_t, kDucIqPacketSize>;
inline constexpr std::chrono::duration<double> kDucPacketPeriod{
    static_cast<double>(kDucSamplesPerPacket) / kDucRateHz};

struct TxDeadlineAdvance {
    std::int64_t nextTarget = 0;
    bool resynchronized = false;
};

// Advance an absolute packet schedule. If execution is already more than one
// complete packet late, restart from now instead of emitting catch-up bursts.
[[nodiscard]] TxDeadlineAdvance advanceDucDeadline(
    std::int64_t previousTarget, std::int64_t now,
    std::int64_t ticksPerPacket) noexcept;

// Wire encoding of one packet (sequence + 240 x int24 BE I,Q).
[[nodiscard]] DucDatagram encodeDucPacket(std::uint32_t sequence,
                                          const DucPacket& packet) noexcept;

class AnanTxPacketizer final {
public:
    using Handler = std::function<void(const DucPacket&)>;

    void setHandler(Handler handler);
    void push(std::span<const std::complex<float>> iq);
    void reset() noexcept;

    [[nodiscard]] std::size_t stagedSamples() const noexcept { return m_fill; }
    [[nodiscard]] std::uint64_t emittedPackets() const noexcept { return m_emitted; }

private:
    DucPacket m_packet{};
    std::size_t m_fill = 0;
    std::uint64_t m_emitted = 0;
    Handler m_handler;
};

class AnanTxPacketPacer final {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    // 20 ms of queue: the pre-key cushion NereusSDR primes on MOX and the
    // headroom a preempted producer needs before the pacer runs dry.
    static constexpr std::size_t kMaximumQueuedPackets = 16;

    void start(TimePoint now) noexcept;
    [[nodiscard]] bool enqueue(const DucPacket& packet);
    // One datagram per period once started. When the queue is empty a
    // SILENT packet is produced (and an underrun counted) rather than
    // nothing: the radio's DUC must keep receiving samples while keyed.
    [[nodiscard]] bool takeDue(TimePoint now, DucDatagram& datagram) noexcept;
    void reset() noexcept;

    [[nodiscard]] std::size_t queuedPackets() const noexcept { return m_queue.size(); }
    [[nodiscard]] std::uint64_t underruns() const noexcept { return m_underruns; }
    [[nodiscard]] std::uint64_t overruns() const noexcept { return m_overruns; }
    [[nodiscard]] std::uint64_t resyncs() const noexcept { return m_resyncs; }
    [[nodiscard]] std::uint32_t nextSequence() const noexcept { return m_sequence; }
    [[nodiscard]] bool started() const noexcept { return m_started; }

private:
    std::deque<DucPacket> m_queue;
    TimePoint m_nextDeadline{};
    std::uint32_t m_sequence = 0;
    std::uint64_t m_underruns = 0;
    std::uint64_t m_overruns = 0;
    std::uint64_t m_resyncs = 0;
    bool m_started = false;
};

} // namespace AetherSDR::anan
