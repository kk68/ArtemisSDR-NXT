// =================================================================
// src/core/backends/anan/AnanTxStream.cpp  (AetherSunSDR)
// =================================================================
// See AnanTxStream.h.
// =================================================================

#include "AnanTxStream.h"

#include <algorithm>
#include <utility>

namespace AetherSDR::anan {

TxDeadlineAdvance advanceDucDeadline(std::int64_t previousTarget,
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

DucDatagram encodeDucPacket(std::uint32_t sequence, const DucPacket& packet) noexcept
{
    // encodeDucIqPacket takes interleaved I,Q floats; a std::complex<float>
    // array is exactly that layout by the standard's guarantee.
    const std::span<const float> pairs(
        reinterpret_cast<const float*>(packet.data()), packet.size() * 2);
    DucDatagram out{};
    encodeDucIqPacket(sequence, pairs, out);
    return out;
}

// ── Packetizer ──────────────────────────────────────────────────────────────

void AnanTxPacketizer::setHandler(Handler handler)
{
    m_handler = std::move(handler);
}

void AnanTxPacketizer::push(std::span<const std::complex<float>> iq)
{
    for (const std::complex<float>& sample : iq) {
        m_packet[m_fill++] = sample;
        if (m_fill == m_packet.size()) {
            m_fill = 0;
            ++m_emitted;
            if (m_handler) {
                m_handler(m_packet);
            }
        }
    }
}

void AnanTxPacketizer::reset() noexcept
{
    m_packet.fill({});
    m_fill = 0;
    m_emitted = 0;
}

// ── Pacer ───────────────────────────────────────────────────────────────────

void AnanTxPacketPacer::start(TimePoint now) noexcept
{
    m_nextDeadline = now;
    m_started = true;
}

bool AnanTxPacketPacer::enqueue(const DucPacket& packet)
{
    if (m_queue.size() >= kMaximumQueuedPackets) {
        ++m_overruns;
        return false;
    }
    m_queue.push_back(packet);
    return true;
}

bool AnanTxPacketPacer::takeDue(TimePoint now, DucDatagram& datagram) noexcept
{
    if (!m_started || now < m_nextDeadline) {
        return false;
    }
    const auto period = std::chrono::duration_cast<Clock::duration>(kDucPacketPeriod);
    if (now - m_nextDeadline > period) {
        // More than a whole packet late: the radio has already run dry for
        // that time and a burst now would only pulse the carrier. Restart
        // the schedule from now and count the resynchronisation.
        m_nextDeadline = now + period;
        ++m_resyncs;
    } else {
        m_nextDeadline += period;
    }
    if (m_queue.empty()) {
        ++m_underruns;
        static const DucPacket silence{};
        datagram = encodeDucPacket(m_sequence++, silence);
        return true;
    }
    datagram = encodeDucPacket(m_sequence++, m_queue.front());
    m_queue.pop_front();
    return true;
}

void AnanTxPacketPacer::reset() noexcept
{
    m_queue.clear();
    m_nextDeadline = {};
    m_sequence = 0;
    m_underruns = 0;
    m_overruns = 0;
    m_resyncs = 0;
    m_started = false;
}

} // namespace AetherSDR::anan
