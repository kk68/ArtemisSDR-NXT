#pragma once

#include <QtGlobal>

#include <atomic>
#include <thread>

namespace AetherSDR {

// Network round trip to a radio by ICMP echo (what `ping` measures), for
// transports whose own protocol has no request/response exchange to time:
// the SunSDR2 DX and openHPSDR Protocol 2 radios stream on a clock and never
// answer a specific datagram. The echo is answered by the radio's network
// stack, outside its SDR protocol, so it measures the network and nothing
// the radio's firmware does with a command.
//
// One 32-byte echo per interval on a worker thread, timed here with the
// steady clock (the OS API reports whole milliseconds, and a LAN radio
// answers in a fraction of one). Lock-free reads for the backend's link tick.
// Windows only for now (IcmpSendEcho needs no privileges there); elsewhere
// supported() is false and every read says "not measured".
class IcmpPinger {
public:
    static constexpr int kIntervalMs = 1000;
    static constexpr int kTimeoutMs = 500;

    IcmpPinger() = default;
    ~IcmpPinger() { stop(); }
    IcmpPinger(const IcmpPinger&) = delete;
    IcmpPinger& operator=(const IcmpPinger&) = delete;

    [[nodiscard]] static bool supported() noexcept;

    // ipv4 in host byte order. Restarting resets the session figures.
    void start(quint32 ipv4);
    void stop();

    // Last reply's round trip in microseconds; -1 before the first reply.
    [[nodiscard]] int lastRttUs() const noexcept { return m_lastRttUs.load(std::memory_order_relaxed); }
    // Largest round trip this session; -1 before the first reply.
    [[nodiscard]] int maxRttUs() const noexcept { return m_maxRttUs.load(std::memory_order_relaxed); }
    // Milliseconds since the last reply; -1 if none yet.
    [[nodiscard]] qint64 lastReplyAgeMs() const noexcept;
    [[nodiscard]] quint64 sent() const noexcept { return m_sent.load(std::memory_order_relaxed); }
    [[nodiscard]] quint64 replies() const noexcept { return m_replies.load(std::memory_order_relaxed); }

private:
    void run(std::stop_token stop, quint32 ipv4);

    std::jthread m_thread;
    std::atomic<int> m_lastRttUs{-1};
    std::atomic<int> m_maxRttUs{-1};
    std::atomic<qint64> m_lastReplySteadyMs{-1};
    std::atomic<quint64> m_sent{0};
    std::atomic<quint64> m_replies{0};
};

} // namespace AetherSDR
