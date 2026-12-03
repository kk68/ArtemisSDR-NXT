#include "IcmpPinger.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#endif

namespace AetherSDR {

namespace {
qint64 steadyMs() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

bool IcmpPinger::supported() noexcept
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

void IcmpPinger::start(quint32 ipv4)
{
    stop();
    m_lastRttUs.store(-1, std::memory_order_relaxed);
    m_maxRttUs.store(-1, std::memory_order_relaxed);
    m_lastReplySteadyMs.store(-1, std::memory_order_relaxed);
    m_sent.store(0, std::memory_order_relaxed);
    m_replies.store(0, std::memory_order_relaxed);
    if (!supported() || ipv4 == 0)
        return;
    m_thread = std::jthread([this, ipv4](std::stop_token stop) { run(std::move(stop), ipv4); });
}

void IcmpPinger::stop()
{
    if (m_thread.joinable()) {
        m_thread.request_stop();
        m_thread.join();
    }
}

qint64 IcmpPinger::lastReplyAgeMs() const noexcept
{
    const qint64 at = m_lastReplySteadyMs.load(std::memory_order_relaxed);
    return at < 0 ? -1 : steadyMs() - at;
}

void IcmpPinger::run(std::stop_token stop, quint32 ipv4)
{
#ifdef Q_OS_WIN
    HANDLE icmp = ::IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE)
        return;
    std::array<char, 32> payload{};
    for (std::size_t i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<char>('a' + (i % 23));
    // Reply buffer: one ICMP_ECHO_REPLY, the echoed payload, and room for an
    // ICMP error message, per the IcmpSendEcho contract.
    std::array<unsigned char, sizeof(ICMP_ECHO_REPLY) + 32 + 8 + 64> reply{};
    const IPAddr destination = htonl(ipv4);

    // Sleep between echoes on a condition variable so stop() wakes it at
    // once instead of waiting out the interval.
    std::mutex mutex;
    std::condition_variable_any wake;
    while (!stop.stop_requested()) {
        m_sent.fetch_add(1, std::memory_order_relaxed);
        const auto t0 = std::chrono::steady_clock::now();
        const DWORD count = ::IcmpSendEcho(icmp, destination, payload.data(),
                                           static_cast<WORD>(payload.size()), nullptr,
                                           reply.data(), static_cast<DWORD>(reply.size()),
                                           kTimeoutMs);
        const auto t1 = std::chrono::steady_clock::now();
        const auto* echo = reinterpret_cast<const ICMP_ECHO_REPLY*>(reply.data());
        if (count > 0 && echo->Status == IP_SUCCESS && echo->Address == destination) {
            const int us = static_cast<int>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            m_lastRttUs.store(us, std::memory_order_relaxed);
            int max = m_maxRttUs.load(std::memory_order_relaxed);
            while (us > max
                   && !m_maxRttUs.compare_exchange_weak(max, us, std::memory_order_relaxed)) {
            }
            m_lastReplySteadyMs.store(steadyMs(), std::memory_order_relaxed);
            m_replies.fetch_add(1, std::memory_order_relaxed);
        }
        std::unique_lock lock(mutex);
        wake.wait_for(lock, stop, std::chrono::milliseconds(kIntervalMs), [] { return false; });
    }
    ::IcmpCloseHandle(icmp);
#else
    Q_UNUSED(stop);
    Q_UNUSED(ipv4);
#endif
}

} // namespace AetherSDR
