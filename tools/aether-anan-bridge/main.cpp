// =================================================================
// tools/aether-anan-bridge/main.cpp  (AetherSunSDR)
// =================================================================
// Radio-side UDP relay for an openHPSDR Protocol 2 radio (ANAN) over a
// routed link (WireGuard). The same job Artemis.SunSDR.Bridge does for the
// SunSDR, shaped for Protocol 2:
//
//   client  --(WAN)-->  bridge:1024..1029  --(LAN)-->  radio:1024..1029
//   client  <--(WAN)--  bridge:N           <--(LAN)--  radio, source port N
//
// Protocol 2 facts the layout follows (AnanProtocol.h, AnanClient.cpp, and
// the Orion MkII family gateware, Anvelina PRO III tree):
//   - the host sends commands to the radio's ports 1024 (general/discovery),
//     1025 (DDC specific), 1026 (DUC specific), 1027 (high priority),
//     1028 (audio to the radio) and 1029 (DUC IQ);
//   - the radio answers to the host's source address and port, and the host
//     tells the streams apart by the RADIO'S SOURCE PORT: 1025 status, 1026
//     mic, 1027+ wideband, 1035+ DDC IQ. So the bridge keeps one socket per
//     port 1024..1043 facing the client and sends each radio packet from the
//     socket bound to the port the radio sent it from;
//   - "set IP" (port 1024, byte 4 = 3) is only honoured as a broadcast
//     (sdr_receive.v ST_SETIP), so the bridge rebroadcasts it on the LAN;
//   - the deadman timer clears run after ~2 s without ANY command packet
//     (Orion.v "Deadman timer", HW_TIMEOUT_COUNT); the host's keepalive is a
//     general packet every 500 ms (Thetis network.c:1436);
//   - the high-priority parser does not check sequence numbers
//     (High_Priority_CC.v "need to check sequence error"), the DUC parser
//     only counts them (byte_to_48bits.v), so re-sent and renumbered
//     packets are safe;
//   - the DUC FIFO (Tx1_IQ_fifo, 4k samples, ~21 ms) has no empty handling:
//     a starved DUC repeats stale samples. Packets must keep coming every
//     1.25 ms while keyed, silence included;
//   - one host at a time: most recent client wins, as the Artemis bridge.
//
// Phase 1: the transparent relay.
// Phase 2 (this file):
//   session keeper  the bridge re-sends the client's last general packet
//                   when the client falls silent, so a WAN stall never
//                   trips the radio's deadman; if the client is silent
//                   while keyed the bridge re-sends its last high-priority
//                   packet with PTT cleared (fail-safe unkey); after a long
//                   silence it sends run=0 and forgets the client;
//   transmit pacer  DUC packets from the client are queued and drained
//                   onto the LAN at exactly 1.25 ms, renumbered, with
//                   zero-IQ packets filling any gap, so WAN jitter never
//                   reaches the radio's FIFO.
//
// Build: g++ -O2 -std=c++20 -pthread -o aether-anan-bridge main.cpp
// Run:   ./aether-anan-bridge --radio <anan-ip> --listen <bridge-host>
// =================================================================

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kFirstPort = 1024;
constexpr int kLastPort = 1043;                 // 1035 + 8 DDCs
constexpr int kPortCount = kLastPort - kFirstPort + 1;
constexpr int kPortGeneral = 1024;
constexpr int kPortHighPriority = 1027;
constexpr int kPortDucIq = 1029;
constexpr int kMaxPacket = 2048;                // P2 packets are <= 1444 bytes
constexpr int kDucPacketBytes = 1444;           // 4 seq + 240 x 48-bit IQ
constexpr long kDucPeriodNs = 1'250'000;        // 240 samples at 192 kHz
constexpr int kStatsSeconds = 10;
// Keeper timing. The client's own keepalive is every 500 ms and the deadman
// ~2 s; 700 ms of silence means the client is late, 250 ms while keyed is
// already too long to leave the PA on.
constexpr int kClientLateMs = 700;
constexpr int kKeepaliveResendMs = 500;
constexpr int kKeyedSilenceUnkeyMs = 250;
constexpr int kForgetClientMs = 30'000;
constexpr int kPacerIdleMs = 200;               // queue empty and unkeyed this long: pacer sleeps

struct Options {
    std::string radio;                          // radio LAN address
    std::string listen = "0.0.0.0";             // client-facing bind address
    std::string broadcast = "255.255.255.255";  // LAN broadcast for set-IP
    int txBufferMs = 60;                        // pacer prefill (latency) in ms
    bool keeper = true;
    bool pacer = true;
};

volatile std::sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

sockaddr_in makeAddr(const std::string& ip, int port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) {
        std::fprintf(stderr, "bad IPv4 address: %s\n", ip.c_str());
        std::exit(2);
    }
    return a;
}

std::string addrText(const sockaddr_in& a)
{
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, buf, sizeof buf);
    return std::string(buf) + ":" + std::to_string(ntohs(a.sin_port));
}

bool sameHost(const sockaddr_in& a, const sockaddr_in& b)
{
    return a.sin_addr.s_addr == b.sin_addr.s_addr;
}

int openUdp(const sockaddr_in& bind_to, bool broadcast)
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { std::perror("socket"); std::exit(1); }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (broadcast) ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    int rcv = 8 * 1024 * 1024, snd = 4 * 1024 * 1024;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &snd, sizeof snd);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&bind_to), sizeof bind_to) < 0) {
        std::fprintf(stderr, "bind %s: %s\n", addrText(bind_to).c_str(), std::strerror(errno));
        std::exit(1);
    }
    return fd;
}

std::int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

void logLine(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logLine(const char* fmt, ...)
{
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%H:%M:%S", std::localtime(&t));
    std::fprintf(stdout, "[%s] ", stamp);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stdout, fmt, ap);
    va_end(ap);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

struct Stats {
    std::uint64_t toRadioPackets = 0, toRadioBytes = 0;
    std::uint64_t toClientPackets = 0, toClientBytes = 0;
    std::uint64_t dropped = 0, setIp = 0, discovery = 0;
    std::uint64_t keeperGeneral = 0, keeperUnkey = 0, keeperStop = 0;
    std::atomic<std::uint64_t> paced{0}, zeroFilled{0}, queueDropped{0};
    std::atomic<int> queueMax{0};
};

// ── Transmit pacer ──────────────────────────────────────────────────────────
// Client DUC packets go into a queue; a thread sends one every 1.25 ms to the
// radio, renumbered, and sends silence when the queue is empty while keyed.
class TxPacer {
public:
    TxPacer(int radioFd, sockaddr_in radioDuc, int prefillPackets, Stats& stats)
        : m_radioFd(radioFd), m_radioDuc(radioDuc), m_prefill(prefillPackets), m_stats(stats) {}

    void start() { m_thread = std::thread([this] { run(); }); }
    void stop()
    {
        m_quit = true;
        m_cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }
    void setPtt(bool on)
    {
        m_ptt = on;
        if (!on) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.clear();
        }
        m_cv.notify_all();
    }
    void push(const std::uint8_t* packet, std::size_t n)
    {
        if (n != kDucPacketBytes) return;
        std::array<std::uint8_t, kDucPacketBytes> copy{};
        std::memcpy(copy.data(), packet, n);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_queue.size() >= static_cast<std::size_t>(m_capacity)) {
                m_queue.pop_front();
                ++m_stats.queueDropped;
            }
            m_queue.push_back(copy);
            const int depth = static_cast<int>(m_queue.size());
            if (depth > m_stats.queueMax.load()) m_stats.queueMax = depth;
            m_lastPushMs = nowMs();
        }
        m_cv.notify_all();
    }

private:
    void run()
    {
        // Real-time priority when allowed (root or CAP_SYS_NICE); otherwise
        // the deadline loop below is still within a few hundred microseconds
        // on an idle box, well inside the radio's 21 ms FIFO.
        sched_param sp{};
        sp.sched_priority = 50;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
            logLine("pacer: no real-time priority (%s); running at normal priority", std::strerror(errno));
        }
        std::array<std::uint8_t, kDucPacketBytes> out{};
        while (!m_quit) {
            // Wait for something to send: packets queued, or keyed.
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [this] { return m_quit || m_ptt || !m_queue.empty(); });
                if (m_quit) break;
                // Prefill: absorb WAN jitter before the first packet goes out.
                m_cv.wait_for(lock, std::chrono::milliseconds(m_prefill * 5 / 4),
                              [this] { return m_quit || static_cast<int>(m_queue.size()) >= m_prefill; });
                if (m_quit) break;
            }
            std::uint32_t sequence = 0;
            timespec next{};
            clock_gettime(CLOCK_MONOTONIC, &next);
            std::int64_t idleSinceMs = 0;
            logLine("pacer: start (queue %d)", queueDepth());
            while (!m_quit) {
                next.tv_nsec += kDucPeriodNs;
                if (next.tv_nsec >= 1'000'000'000L) { next.tv_nsec -= 1'000'000'000L; ++next.tv_sec; }
                while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr) == EINTR) {}
                bool havePacket = false;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (!m_queue.empty()) {
                        out = m_queue.front();
                        m_queue.pop_front();
                        havePacket = true;
                    }
                }
                if (!havePacket) {
                    if (!m_ptt) {
                        // Unkeyed and nothing queued: the client's pre-key
                        // zero packets have drained. Idle after a grace period.
                        if (idleSinceMs == 0) idleSinceMs = nowMs();
                        if (nowMs() - idleSinceMs > kPacerIdleMs) break;
                    } else {
                        idleSinceMs = 0;
                    }
                    out.fill(0);
                    if (m_ptt) ++m_stats.zeroFilled;
                    else continue;   // unkeyed: no need to feed silence
                } else {
                    idleSinceMs = 0;
                }
                out[0] = static_cast<std::uint8_t>(sequence >> 24);
                out[1] = static_cast<std::uint8_t>(sequence >> 16);
                out[2] = static_cast<std::uint8_t>(sequence >> 8);
                out[3] = static_cast<std::uint8_t>(sequence);
                ++sequence;
                ::sendto(m_radioFd, out.data(), out.size(), 0,
                         reinterpret_cast<const sockaddr*>(&m_radioDuc), sizeof m_radioDuc);
                ++m_stats.paced;
            }
            logLine("pacer: idle (paced %llu, zero-filled %llu, queue max %d)",
                    static_cast<unsigned long long>(m_stats.paced.load()),
                    static_cast<unsigned long long>(m_stats.zeroFilled.load()), m_stats.queueMax.load());
        }
    }
    int queueDepth()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return static_cast<int>(m_queue.size());
    }

    int m_radioFd;
    sockaddr_in m_radioDuc;
    int m_prefill;
    int m_capacity = 400;                       // 500 ms of packets
    Stats& m_stats;
    std::deque<std::array<std::uint8_t, kDucPacketBytes>> m_queue;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::atomic<bool> m_ptt{false};
    std::atomic<bool> m_quit{false};
    std::int64_t m_lastPushMs = 0;
    std::thread m_thread;
};

void usage()
{
    std::fprintf(stderr,
        "usage: aether-anan-bridge --radio <radio LAN ip> [--listen <bind ip>] "
        "[--broadcast <lan broadcast>] [--tx-buffer-ms N] [--no-keeper] [--no-pacer]\n"
        "  --radio         the ANAN's address on the bridge machine's LAN (required)\n"
        "  --listen        address the remote client talks to (default 0.0.0.0: every interface;\n"
        "                  on a machine that also sees other controllers, give the WireGuard address)\n"
        "  --broadcast     LAN broadcast used to relay the set-IP command (default 255.255.255.255)\n"
        "  --tx-buffer-ms  transmit prefill, the latency that absorbs WAN jitter (default 60)\n"
        "  --no-keeper     do not keep the radio's session alive while the client is silent\n"
        "  --no-pacer      pass DUC packets through untouched (LAN use only)\n");
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", what); usage(); std::exit(2); }
            return argv[++i];
        };
        if (a == "--radio") opt.radio = next("--radio");
        else if (a == "--listen") opt.listen = next("--listen");
        else if (a == "--broadcast") opt.broadcast = next("--broadcast");
        else if (a == "--tx-buffer-ms") opt.txBufferMs = std::atoi(next("--tx-buffer-ms").c_str());
        else if (a == "--no-keeper") opt.keeper = false;
        else if (a == "--no-pacer") opt.pacer = false;
        else { usage(); return 2; }
    }
    if (opt.radio.empty()) { usage(); return 2; }
    if (opt.txBufferMs < 5) opt.txBufferMs = 5;
    if (opt.txBufferMs > 400) opt.txBufferMs = 400;

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const sockaddr_in radioBase = makeAddr(opt.radio, 0);
    const sockaddr_in lanBroadcast = makeAddr(opt.broadcast, kPortGeneral);
    sockaddr_in radioDuc = radioBase;
    radioDuc.sin_port = htons(kPortDucIq);

    std::array<int, kPortCount> clientFd{};
    for (int p = 0; p < kPortCount; ++p) {
        clientFd[static_cast<std::size_t>(p)] = openUdp(makeAddr(opt.listen, kFirstPort + p), false);
    }
    const int radioFd = openUdp(makeAddr("0.0.0.0", 0), true);

    Stats stats, lastStats;
    const int prefillPackets = opt.txBufferMs * 1000 / (kDucPeriodNs / 1000);
    TxPacer pacer(radioFd, radioDuc, prefillPackets, stats);
    if (opt.pacer) pacer.start();

    logLine("aether-anan-bridge: radio %s, listening on %s ports %d..%d, set-IP broadcast %s, "
            "keeper %s, pacer %s (%d ms prefill = %d packets)",
            opt.radio.c_str(), opt.listen.c_str(), kFirstPort, kLastPort, opt.broadcast.c_str(),
            opt.keeper ? "on" : "off", opt.pacer ? "on" : "off", opt.txBufferMs, prefillPackets);

    sockaddr_in client{};
    bool haveClient = false;
    std::int64_t lastClientMs = 0, lastKeeperSendMs = 0;
    // The client's last general and high-priority packets, for the keeper.
    std::array<std::uint8_t, 60> lastGeneral{};
    bool haveGeneral = false;
    std::vector<std::uint8_t> lastHighPriority;
    bool clientRun = false, clientPtt = false, keeperUnkeyed = false;
    auto lastReport = std::chrono::steady_clock::now();

    auto forgetClient = [&] {
        haveClient = false;
        haveGeneral = false;
        lastHighPriority.clear();
        clientRun = clientPtt = keeperUnkeyed = false;
        pacer.setPtt(false);
    };

    std::vector<pollfd> fds;
    fds.reserve(kPortCount + 1);
    for (int fd : clientFd) fds.push_back(pollfd{fd, POLLIN, 0});
    fds.push_back(pollfd{radioFd, POLLIN, 0});

    std::array<std::uint8_t, kMaxPacket> buf{};
    while (!g_stop) {
        int ready = ::poll(fds.data(), fds.size(), 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            std::perror("poll");
            break;
        }
        for (std::size_t i = 0; ready > 0 && i < fds.size(); ++i) {
            if (!(fds[i].revents & POLLIN)) continue;
            --ready;
            sockaddr_in from{};
            socklen_t fromLen = sizeof from;
            const ssize_t n = ::recvfrom(fds[i].fd, buf.data(), buf.size(), 0,
                                         reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n <= 0) continue;

            if (fds[i].fd == radioFd) {
                if (!haveClient || !sameHost(from, radioBase)) continue;
                const int srcPort = ntohs(from.sin_port);
                if (srcPort < kFirstPort || srcPort > kLastPort) continue;
                const int out = clientFd[static_cast<std::size_t>(srcPort - kFirstPort)];
                if (::sendto(out, buf.data(), static_cast<std::size_t>(n), 0,
                             reinterpret_cast<const sockaddr*>(&client), sizeof client) == n) {
                    ++stats.toClientPackets;
                    stats.toClientBytes += static_cast<std::uint64_t>(n);
                } else {
                    ++stats.dropped;
                }
                continue;
            }

            // Client -> radio. The destination port is this socket's port.
            const int destPort = kFirstPort + static_cast<int>(i);
            if (sameHost(from, radioBase)) continue;
            if (!haveClient || client.sin_addr.s_addr != from.sin_addr.s_addr
                || client.sin_port != from.sin_port) {
                if (haveClient) forgetClient();
                client = from;
                haveClient = true;
                logLine("client %s (most recent sender wins)", addrText(client).c_str());
            }
            lastClientMs = nowMs();

            if (destPort == kPortGeneral && n >= 15) {
                const std::uint8_t cmd = buf[4];
                if (cmd == 0x02) ++stats.discovery;
                if (cmd == 0x00 && n == 60) {
                    std::memcpy(lastGeneral.data(), buf.data(), 60);
                    haveGeneral = true;
                }
                if (cmd == 0x03) {
                    ++stats.setIp;
                    ::sendto(radioFd, buf.data(), static_cast<std::size_t>(n), 0,
                             reinterpret_cast<const sockaddr*>(&lanBroadcast), sizeof lanBroadcast);
                    logLine("set-IP rebroadcast on %s -> %u.%u.%u.%u", opt.broadcast.c_str(),
                            buf[11], buf[12], buf[13], buf[14]);
                    continue;
                }
            } else if (destPort == kPortHighPriority && n >= 5) {
                lastHighPriority.assign(buf.begin(), buf.begin() + n);
                clientRun = (buf[4] & 0x01) != 0;
                const bool ptt = (buf[4] & 0x02) != 0;
                if (ptt != clientPtt) {
                    clientPtt = ptt;
                    keeperUnkeyed = false;
                    pacer.setPtt(ptt);
                    logLine("client %s", ptt ? "keyed" : "unkeyed");
                }
            } else if (destPort == kPortDucIq && opt.pacer) {
                pacer.push(buf.data(), static_cast<std::size_t>(n));
                ++stats.toRadioPackets;
                stats.toRadioBytes += static_cast<std::uint64_t>(n);
                continue;
            }
            sockaddr_in radio = radioBase;
            radio.sin_port = htons(static_cast<std::uint16_t>(destPort));
            if (::sendto(radioFd, buf.data(), static_cast<std::size_t>(n), 0,
                         reinterpret_cast<const sockaddr*>(&radio), sizeof radio) == n) {
                ++stats.toRadioPackets;
                stats.toRadioBytes += static_cast<std::uint64_t>(n);
            } else {
                ++stats.dropped;
            }
        }

        // ── Session keeper ────────────────────────────────────────────────
        if (opt.keeper && haveClient) {
            const std::int64_t silentMs = nowMs() - lastClientMs;
            if (clientPtt && !keeperUnkeyed && silentMs > kKeyedSilenceUnkeyMs && !lastHighPriority.empty()) {
                std::vector<std::uint8_t> unkey = lastHighPriority;
                unkey[4] &= static_cast<std::uint8_t>(~0x02);
                sockaddr_in radio = radioBase;
                radio.sin_port = htons(kPortHighPriority);
                ::sendto(radioFd, unkey.data(), unkey.size(), 0,
                         reinterpret_cast<const sockaddr*>(&radio), sizeof radio);
                keeperUnkeyed = true;
                pacer.setPtt(false);
                ++stats.keeperUnkey;
                logLine("keeper: client silent %lld ms while keyed -> PTT cleared", static_cast<long long>(silentMs));
            }
            if (clientRun && silentMs > kForgetClientMs) {
                if (!lastHighPriority.empty()) {
                    std::vector<std::uint8_t> stop = lastHighPriority;
                    stop[4] &= static_cast<std::uint8_t>(~0x03);
                    sockaddr_in radio = radioBase;
                    radio.sin_port = htons(kPortHighPriority);
                    ::sendto(radioFd, stop.data(), stop.size(), 0,
                             reinterpret_cast<const sockaddr*>(&radio), sizeof radio);
                }
                ++stats.keeperStop;
                logLine("keeper: client silent %lld s -> radio stopped, client forgotten",
                        static_cast<long long>(silentMs / 1000));
                forgetClient();
            } else if (clientRun && haveGeneral && silentMs > kClientLateMs
                       && nowMs() - lastKeeperSendMs >= kKeepaliveResendMs) {
                sockaddr_in radio = radioBase;
                radio.sin_port = htons(kPortGeneral);
                ::sendto(radioFd, lastGeneral.data(), lastGeneral.size(), 0,
                         reinterpret_cast<const sockaddr*>(&radio), sizeof radio);
                lastKeeperSendMs = nowMs();
                if (++stats.keeperGeneral == 1 || stats.keeperGeneral % 20 == 0) {
                    logLine("keeper: client silent %lld ms -> general packet re-sent (deadman held)",
                            static_cast<long long>(silentMs));
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - lastReport >= std::chrono::seconds(kStatsSeconds)) {
            const double secs = std::chrono::duration<double>(now - lastReport).count();
            const double downMbit = (stats.toClientBytes - lastStats.toClientBytes) * 8.0 / 1e6 / secs;
            const double upMbit = (stats.toRadioBytes - lastStats.toRadioBytes) * 8.0 / 1e6 / secs;
            logLine("stats: to client %.2f Mbit/s (%llu pkt), to radio %.2f Mbit/s (%llu pkt), dropped %llu, "
                    "discovery %llu, set-ip %llu, paced %llu, zero-filled %llu, queue max %d, "
                    "keeper general %llu unkey %llu stop %llu%s",
                    downMbit, static_cast<unsigned long long>(stats.toClientPackets - lastStats.toClientPackets),
                    upMbit, static_cast<unsigned long long>(stats.toRadioPackets - lastStats.toRadioPackets),
                    static_cast<unsigned long long>(stats.dropped),
                    static_cast<unsigned long long>(stats.discovery),
                    static_cast<unsigned long long>(stats.setIp),
                    static_cast<unsigned long long>(stats.paced.load()),
                    static_cast<unsigned long long>(stats.zeroFilled.load()),
                    stats.queueMax.load(),
                    static_cast<unsigned long long>(stats.keeperGeneral),
                    static_cast<unsigned long long>(stats.keeperUnkey),
                    static_cast<unsigned long long>(stats.keeperStop),
                    haveClient ? "" : " (no client)");
            lastStats.toClientBytes = stats.toClientBytes;
            lastStats.toClientPackets = stats.toClientPackets;
            lastStats.toRadioBytes = stats.toRadioBytes;
            lastStats.toRadioPackets = stats.toRadioPackets;
            lastReport = now;
        }
    }

    pacer.stop();
    for (int fd : clientFd) ::close(fd);
    ::close(radioFd);
    logLine("aether-anan-bridge: stopped");
    return 0;
}
