// anan_tx_stream_test — the DUC packetizer, the wire encoding, the deadline
// advance and the pacer, plus a wall-clock loopback: 800 packets/s held for
// one second with no bursts (A4/T0 exit criterion).

#include "core/backends/anan/AnanTxStream.h"

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

using namespace AetherSDR::anan;

namespace {

int g_failed = 0;

void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) ++g_failed;
}

std::int32_t be24(const DucDatagram& d, std::size_t off)
{
    std::int32_t v = (d[off] << 16) | (d[off + 1] << 8) | d[off + 2];
    if (v & 0x800000) v -= 0x1000000;
    return v;
}

} // namespace

int main()
{
    // ---- encoding ----
    {
        DucPacket packet{};
        packet[0] = {0.5F, -0.5F};
        packet[1] = {1.0F, -1.0F};
        packet[239] = {0.25F, 0.125F};
        const DucDatagram d = encodeDucPacket(0x01020304u, packet);
        check(d.size() == kDucIqPacketSize, "datagram is 1444 bytes");
        check(d[0] == 1 && d[1] == 2 && d[2] == 3 && d[3] == 4, "sequence big-endian at 0..3");
        check(be24(d, 4) == 4194303 && be24(d, 7) == -4194303, "sample 0: 0.5 -> +2^22-1, -0.5 -> -(2^22-1)");
        check(be24(d, 10) == 8388607 && be24(d, 13) == -8388607, "sample 1 clamps at full scale");
        check(be24(d, 4 + 239 * 6) == 2097151, "sample 239 lands at the end of the payload");
    }

    // ---- packetizer: 256-sample DSP blocks -> 240-sample packets ----
    {
        AnanTxPacketizer packetizer;
        std::vector<DucPacket> out;
        packetizer.setHandler([&](const DucPacket& p) { out.push_back(p); });
        std::vector<std::complex<float>> block(256);
        for (int b = 0; b < 15; ++b) {
            for (int i = 0; i < 256; ++i) block[static_cast<std::size_t>(i)] = {static_cast<float>(b * 256 + i), 0.0F};
            packetizer.push(block);
        }
        // 15 x 256 = 3840 samples = exactly 16 packets of 240.
        check(out.size() == 16 && packetizer.stagedSamples() == 0, "3840 samples regroup into 16 packets");
        bool contiguous = true;
        for (std::size_t p = 0; p < out.size() && contiguous; ++p)
            for (std::size_t i = 0; i < 240; ++i)
                if (out[p][i].real() != static_cast<float>(p * 240 + i)) { contiguous = false; break; }
        check(contiguous, "packets carry the samples in order with no gaps");
        packetizer.reset();
        check(packetizer.stagedSamples() == 0 && packetizer.emittedPackets() == 0, "reset clears staging");
    }

    // ---- deadline advance ----
    {
        const auto a = advanceDucDeadline(1000, 1500, 1000);
        check(a.nextTarget == 2000 && !a.resynchronized, "on time: next = previous + period");
        const auto b = advanceDucDeadline(1000, 3500, 1000);
        check(b.nextTarget == 4500 && b.resynchronized, "more than a packet late: restart from now, no burst");
        const auto c = advanceDucDeadline(1000, 2900, 1000);
        check(c.nextTarget == 2000 && !c.resynchronized, "less than a packet late: catch up one period");
    }

    // ---- pacer queue semantics ----
    {
        AnanTxPacketPacer pacer;
        DucDatagram d{};
        check(!pacer.takeDue(AnanTxPacketPacer::Clock::now(), d), "nothing due before start");
        const auto t0 = AnanTxPacketPacer::Clock::now();
        pacer.start(t0);
        DucPacket p{};
        p.fill({0.5F, 0.0F});
        for (std::size_t i = 0; i < AnanTxPacketPacer::kMaximumQueuedPackets; ++i) check(pacer.enqueue(p), "enqueue within capacity");
        check(!pacer.enqueue(p) && pacer.overruns() == 1, "enqueue past capacity counts an overrun");
        check(pacer.takeDue(t0, d) && be24(d, 4) == 4194303 && pacer.nextSequence() == 1, "first packet due at start carries queued audio");
        check(!pacer.takeDue(t0, d), "second packet not due until a period later");
        const auto t1 = t0 + std::chrono::microseconds(1250);
        check(pacer.takeDue(t1, d) && be24(d, 4) == 4194303, "second packet due after 1.25 ms");
        pacer.reset();
        pacer.start(t0);
        check(pacer.takeDue(t0, d) && be24(d, 4) == 0 && pacer.underruns() == 1,
              "empty queue yields a silent packet and counts an underrun");
        const auto late = t0 + std::chrono::milliseconds(20);
        check(pacer.takeDue(late, d) && pacer.resyncs() == 1, "20 ms late: one packet and a resync");
        check(!pacer.takeDue(late + std::chrono::microseconds(1000), d),
              "after a resync the next packet is a full period away, not a burst");
    }

    // ---- wall-clock loopback: hold 800 packets/s for one second ----
    {
        AnanTxPacketPacer pacer;
        DucPacket p{};
        const auto start = AnanTxPacketPacer::Clock::now();
        pacer.start(start);
        std::vector<std::chrono::steady_clock::time_point> stamps;
        stamps.reserve(1000);
        DucDatagram d{};
        while (AnanTxPacketPacer::Clock::now() - start < std::chrono::seconds(1)) {
            (void)pacer.enqueue(p);
            const auto now = AnanTxPacketPacer::Clock::now();
            if (pacer.takeDue(now, d)) {
                stamps.push_back(now);
            } else {
                std::this_thread::yield();
            }
        }
        const std::size_t n = stamps.size();
        std::size_t maxBurst = 0;
        double maxGapUs = 0.0;
        for (std::size_t i = 1; i < n; ++i) {
            const double gapUs = std::chrono::duration<double, std::micro>(stamps[i] - stamps[i - 1]).count();
            maxGapUs = std::max(maxGapUs, gapUs);
            // A burst is several packets inside one period.
            std::size_t burst = 1;
            for (std::size_t j = i; j < n && std::chrono::duration<double, std::micro>(stamps[j] - stamps[i - 1]).count() < 1250.0; ++j) ++burst;
            maxBurst = std::max(maxBurst, burst);
        }
        std::cout << "loopback: " << n << " packets in 1 s, max gap " << maxGapUs
                  << " us, max burst " << maxBurst << ", resyncs " << pacer.resyncs() << '\n';
        check(n >= 780 && n <= 820, "loopback holds 800 +/- 20 packets per second");
        // A stall longer than a period restarts the schedule instead of
        // catching up, so no more than two packets can ever share a period.
        check(maxBurst <= 2, "no burst: at most two packets inside one period");
    }

    std::cout << (g_failed == 0 ? "anan_tx_stream_test: all checks passed" : "anan_tx_stream_test: FAILED") << '\n';
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
