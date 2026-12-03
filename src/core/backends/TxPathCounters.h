#pragma once

#include "core/backends/IRadioBackend.h"

#include <QElapsedTimer>

#include <algorithm>
#include <atomic>

namespace AetherSDR {

// Transmit-path health counters, written by a backend's TX pacer thread (the
// thread that puts TX IQ on the wire at the radio's fixed packet rate) and
// read by the main thread once a second. Lock-free: the pacer is a real-time
// thread and must never wait on a reader.
struct TxPathCounters {
    std::atomic<quint64> packets{0};        // datagrams sent
    std::atomic<quint64> silencePadded{0};  // sent as silence: TX audio queue was empty
    std::atomic<quint64> lateResyncs{0};    // > 1 packet late, schedule restarted
    std::atomic<quint64> sendFailures{0};
    std::atomic<int> worstLateUs{-1};       // largest lateness since the last read

    void noteLateUs(int us) noexcept
    {
        int current = worstLateUs.load(std::memory_order_relaxed);
        while (us > current
               && !worstLateUs.compare_exchange_weak(current, us, std::memory_order_relaxed)) {
        }
    }

    void reset() noexcept
    {
        packets.store(0, std::memory_order_relaxed);
        silencePadded.store(0, std::memory_order_relaxed);
        lateResyncs.store(0, std::memory_order_relaxed);
        sendFailures.store(0, std::memory_order_relaxed);
        worstLateUs.store(-1, std::memory_order_relaxed);
    }
};

// Main-thread side: turns the counters into LinkStats::TxPath with rates over
// the interval since the previous snapshot (the backend's 1 s link tick), so a
// reader never differences two snapshots that straddle a refresh.
class TxPathPublisher {
public:
    void reset() noexcept
    {
        m_clock.invalidate();
        m_lastPackets = m_lastSilence = m_lastLate = 0;
    }

    IRadioBackend::LinkStats::TxPath snapshot(TxPathCounters& c, bool keyed,
                                              double nominalPacketsPerSecond)
    {
        IRadioBackend::LinkStats::TxPath tx;
        tx.measured = true;
        tx.keyed = keyed;
        tx.nominalPacketsPerSecond = nominalPacketsPerSecond;
        tx.packets = c.packets.load(std::memory_order_relaxed);
        tx.silencePadded = c.silencePadded.load(std::memory_order_relaxed);
        tx.lateResyncs = c.lateResyncs.load(std::memory_order_relaxed);
        tx.sendFailures = c.sendFailures.load(std::memory_order_relaxed);
        tx.worstLateUs = c.worstLateUs.exchange(-1, std::memory_order_relaxed);

        const qint64 elapsedMs = m_clock.isValid() ? m_clock.restart() : 0;
        if (!m_clock.isValid())
            m_clock.start();
        if (elapsedMs > 0) {
            const double s = static_cast<double>(elapsedMs) / 1000.0;
            auto rate = [s](quint64 now, quint64 before) {
                return now >= before ? static_cast<double>(now - before) / s : 0.0;
            };
            tx.packetsPerSecond = rate(tx.packets, m_lastPackets);
            tx.silencePaddedPerSecond = rate(tx.silencePadded, m_lastSilence);
            tx.lateResyncsPerSecond = rate(tx.lateResyncs, m_lastLate);
        }
        m_lastPackets = tx.packets;
        m_lastSilence = tx.silencePadded;
        m_lastLate = tx.lateResyncs;
        return tx;
    }

private:
    QElapsedTimer m_clock;
    quint64 m_lastPackets = 0;
    quint64 m_lastSilence = 0;
    quint64 m_lastLate = 0;
};

} // namespace AetherSDR
