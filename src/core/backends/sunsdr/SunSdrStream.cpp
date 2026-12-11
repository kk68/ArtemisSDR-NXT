#include "SunSdrStream.h"

#include <QNetworkDatagram>
#include <QThread>
#include <QUdpSocket>
#include <QVariant>

#include <algorithm>
#include <chrono>

#ifdef Q_OS_WIN
// winsock2.h pulls in windows.h, whose min/max function-like macros would
// otherwise break std::max below (same guard as AnanClient.cpp).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <mstcpip.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
// Documented value (Winsock SIO_UDP_CONNRESET = _WSAIOW(IOC_VENDOR, 12));
// some SDK headers gate it behind version macros the build does not set.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <sys/socket.h>
#endif

namespace {
// The IQ stream is 1210-byte datagrams at 1562.5/s per receiver (312.5 kS/s,
// 200 complex samples each): about 1.9 MB/s, 3.8 MB/s with RX2 on. The
// Windows default receive buffer (64 KB) therefore holds only ~34 ms of one
// receiver, ~17 ms of two. The receive thread blocks inside WDSP for every
// audio block, so any stall longer than that -- a plug-in block, a page
// fault, a preempted WDSP worker -- overflowed the kernel buffer and the
// dropped datagrams were heard as short chops. The ANAN client asks for 4 MB
// for the same reason (AnanClient.cpp); match it: about two seconds of IQ.
constexpr int kReceiveBufferBytes = 0x400000;
} // namespace

namespace AetherSDR::sunsdr {

SunSdrStream::SunSdrStream(QObject* parent)
    : QObject(parent), m_socket(new QUdpSocket(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &SunSdrStream::onReadyRead);
}

SunSdrStream::~SunSdrStream()
{
    if (m_idleThread.joinable()) {
        m_idleThread.request_stop();
        m_idleThread.join();
    }
}

bool SunSdrStream::open(const QHostAddress& radio, FrameHandler handler,
                        quint16 localPort, quint16 sourcePort,
                        TelemetryHandler telemetryHandler)
{
    if (radio.protocol() != QAbstractSocket::IPv4Protocol || !handler
        || sourcePort == 0) {
        return false;
    }
    close();
    if (!m_socket->bind(QHostAddress::AnyIPv4, localPort)) {
        return false;
    }
    m_socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption,
                              QVariant(kReceiveBufferBytes));
    m_receiveBufferBytes =
        m_socket->socketOption(QAbstractSocket::ReceiveBufferSizeSocketOption).toInt();
#ifdef Q_OS_WIN
    // A stray ICMP port-unreachable (the radio restarting, a firewall reply)
    // otherwise makes Windows report WSAECONNRESET on the next receive of a
    // connected UDP socket, which Qt surfaces as a socket error and the IQ
    // loop stops. The ANAN client disables it for the same reason.
    {
        BOOL enable = FALSE;
        DWORD bytes = 0;
        WSAIoctl(static_cast<SOCKET>(m_socket->socketDescriptor()), SIO_UDP_CONNRESET,
                 &enable, sizeof(enable), nullptr, 0, &bytes, nullptr, nullptr);
    }
#endif
    m_radio = radio;
    m_sourcePort = sourcePort;
    m_handler = std::move(handler);
    m_telemetryHandler = std::move(telemetryHandler);
    m_socket->connectToHost(m_radio, m_sourcePort, QIODevice::ReadWrite);
    if (!m_socket->waitForConnected(100)) {
        close();
        return false;
    }
    return true;
}

void SunSdrStream::startIdleTraffic()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this]() { startIdleTraffic(); },
                                  Qt::BlockingQueuedConnection);
        return;
    }
    if (m_socket->state() != QAbstractSocket::ConnectedState || m_radio.isNull())
        return;
    if (m_idleThread.joinable()) {
        const std::lock_guard<std::mutex> lock(m_idleSendMutex);
        m_idlePaused = false;
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(m_idleSendMutex);
        m_idlePaused = false;
    }
    const qintptr descriptor = m_socket->socketDescriptor();
    m_idleThread = std::jthread([this, descriptor](std::stop_token stop) {
        runIdlePacer(std::move(stop), descriptor);
    });
}

void SunSdrStream::stopIdleTraffic()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this]() { stopIdleTraffic(); },
                                  Qt::BlockingQueuedConnection);
        return;
    }
    // Pause, never join, on the keying path (see m_idleSendMutex).
    const std::lock_guard<std::mutex> lock(m_idleSendMutex);
    m_idlePaused = true;
}

void SunSdrStream::haltIdleThread()
{
    if (m_idleThread.joinable()) {
        m_idleThread.request_stop();
        m_idleThread.join();
    }
}

// The RX-idle stream is the TX-direction 0xFE datagram with an all-zero
// payload, sent continuously while receiving at the same 195.3125/s cadence
// as TX (one per 5.12 ms; 312500 / 200 / 8). ArtemisSDR-Next sends it from a
// dedicated thread on a fixed 5 ms schedule. It used to be sent here from a
// 1 ms QTimer on the stream thread, but that thread blocks inside WDSP for
// every audio block, so the timer fired late and then caught up in bursts of
// up to eight datagrams. Measured 2026-09-24: with the bursty sender the
// radio delivered 1558.5-1559.3 IQ datagrams/s against 1562.5 nominal with
// contiguous sequence numbers, 0.2-0.25% of the audio, heard as periodic
// short chops. Whether the radio clocks or flow-controls its RX output from
// these datagrams is not documented; this thread removes the burstiness so
// the measurement can decide. A stall longer than two periods resynchronises
// the schedule instead of bursting.
void SunSdrStream::runIdlePacer(std::stop_token stop, qintptr descriptor) noexcept
{
    std::array<std::uint8_t, kIqDatagramBytes> idle{};
    idle[0] = 0x32;
    idle[1] = 0xff;
    idle[2] = 0xfe;
    idle[3] = 0xff;
    idle[4] = 0xb0;
    idle[5] = 0x04;
    idle[8] = 0x01;
    idle[9] = 0x00;
    std::uint16_t sequence = 0;
    using Clock = std::chrono::steady_clock;
    constexpr auto kPeriod = std::chrono::nanoseconds(5'120'000);
#ifdef Q_OS_WIN
    const bool timerResolutionRaised = ::timeBeginPeriod(1) == TIMERR_NOERROR;
    // Above normal, not time-critical: Artemis notes a time-critical pacer
    // preempts the UDP receive thread and produces late RX packets.
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
    auto next = Clock::now() + kPeriod;
    while (!stop.stop_requested()) {
        std::this_thread::sleep_until(next);
        if (stop.stop_requested())
            break;
        idle[6] = static_cast<std::uint8_t>(sequence);
        idle[7] = static_cast<std::uint8_t>(sequence >> 8);
        {
            const std::lock_guard<std::mutex> lock(m_idleSendMutex);
            if (!m_idlePaused) {
#ifdef Q_OS_WIN
                const int sent = ::send(static_cast<SOCKET>(descriptor),
                                        reinterpret_cast<const char*>(idle.data()),
                                        static_cast<int>(idle.size()), 0);
#else
                const ssize_t sent = ::send(static_cast<int>(descriptor), idle.data(),
                                            idle.size(), 0);
#endif
                if (sent == static_cast<decltype(sent)>(idle.size())) {
                    m_idleSent.fetch_add(1, std::memory_order_relaxed);
                    m_txBytes.fetch_add(idle.size(), std::memory_order_relaxed);
                    ++sequence;
                }
            }
        }
        next += kPeriod;
        const auto now = Clock::now();
        if (now > next + kPeriod) {
            m_idleLate.fetch_add(1, std::memory_order_relaxed);
            next = now + kPeriod;
        }
    }
#ifdef Q_OS_WIN
    if (timerResolutionRaised)
        ::timeEndPeriod(1);
#endif
}

bool SunSdrStream::sendTxDatagram(std::span<const std::uint8_t> datagram)
{
    if (m_socket->state() != QAbstractSocket::ConnectedState || m_radio.isNull()
        || datagram.size() != kIqDatagramBytes) {
        return false;
    }
    const QByteArray bytes(reinterpret_cast<const char*>(datagram.data()),
                           static_cast<qsizetype>(datagram.size()));
    if (m_socket->write(bytes) != bytes.size())
        return false;
    m_txBytes.fetch_add(static_cast<std::uint64_t>(bytes.size()), std::memory_order_relaxed);
    return true;
}

void SunSdrStream::close()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this]() { close(); },
                                  Qt::BlockingQueuedConnection);
        return;
    }
    haltIdleThread();
    m_socket->close();
    m_radio.clear();
    m_handler = {};
    m_telemetryHandler = {};
    m_lastSequence = {};
    m_lastIqClock = {};
    m_missingPerReceiver = {};
    m_iqPerReceiver = {};
    m_telemetry = 0;
    m_resyncRequested.store(false, std::memory_order_relaxed);
    m_largestGap = 0;
    m_receiveBufferBytes = 0;
    m_accepted = 0;
    m_rejected = 0;
    m_missing = 0;
    m_idleSent.store(0, std::memory_order_relaxed);
    m_idleLate.store(0, std::memory_order_relaxed);
    m_rxBytes = 0;
    m_iqBytesPerReceiver = {};
    m_telemetryBytes = 0;
    m_txBytes.store(0, std::memory_order_relaxed);
    m_gapWindow.reset();
}

quint16 SunSdrStream::localPort() const noexcept { return m_socket->localPort(); }
qintptr SunSdrStream::socketDescriptor() const noexcept
{
    if (QThread::currentThread() != thread()) {
        qintptr descriptor = -1;
        QMetaObject::invokeMethod(const_cast<SunSdrStream*>(this),
                                  [this, &descriptor]() {
            descriptor = m_socket->socketDescriptor();
        }, Qt::BlockingQueuedConnection);
        return descriptor;
    }
    return m_socket->socketDescriptor();
}
quint32 SunSdrStream::radioIpv4() const noexcept { return m_radio.toIPv4Address(); }
quint16 SunSdrStream::radioStreamPort() const noexcept { return m_sourcePort; }
std::uint64_t SunSdrStream::acceptedPackets() const noexcept { return m_accepted; }
std::uint64_t SunSdrStream::rejectedPackets() const noexcept { return m_rejected; }
std::uint64_t SunSdrStream::missingPackets() const noexcept { return m_missing; }
std::uint64_t SunSdrStream::missingPackets(int receiver) const noexcept
{
    return (receiver >= 0 && receiver < 2)
        ? m_missingPerReceiver[static_cast<std::size_t>(receiver)] : 0;
}
std::uint64_t SunSdrStream::iqPackets(int receiver) const noexcept
{
    return (receiver >= 0 && receiver < 2)
        ? m_iqPerReceiver[static_cast<std::size_t>(receiver)] : 0;
}
std::uint64_t SunSdrStream::telemetryPackets() const noexcept { return m_telemetry; }
std::uint32_t SunSdrStream::takeLargestGap() noexcept
{
    const std::uint32_t gap = m_largestGap;
    m_largestGap = 0;
    return gap;
}
std::uint64_t SunSdrStream::idlePacketsSent() const noexcept
{
    return m_idleSent.load(std::memory_order_relaxed);
}
int SunSdrStream::receiveBufferBytes() const noexcept { return m_receiveBufferBytes; }
void SunSdrStream::requestSequenceResync() noexcept
{
    m_resyncRequested.store(true, std::memory_order_release);
}

void SunSdrStream::onReadyRead()
{
    m_gapWindow.onWakeup();
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        if (datagram.senderAddress() != m_radio || datagram.senderPort() != m_sourcePort) {
            ++m_rejected;
            continue;
        }
        const QByteArray data = datagram.data();
        m_rxBytes += static_cast<std::uint64_t>(data.size());
        const auto bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(data.constData()),
            static_cast<std::size_t>(data.size()));
        if ((bytes.size() == 22 || bytes.size() == 34 || bytes.size() == 42)
            && bytes[0] == 0x32 && bytes[1] == 0xff
            && bytes[3] == 0x1f) {
            ++m_accepted;
            ++m_telemetry;
            m_telemetryBytes += bytes.size();
            if (m_telemetryHandler) {
                m_telemetryHandler(bytes);
            }
            continue;
        }
        // ArtemisSDR's working RX path identifies the first wire component as
        // Q. Keep this policy at the boundary so the DSP receives named I/Q.
        const std::optional<IqDatagram> frame = decodeIq(bytes, ComponentOrder::FirstIsQ);
        if (!frame) {
            ++m_rejected;
            continue;
        }
        if (m_resyncRequested.exchange(false, std::memory_order_acq_rel)) {
            m_lastSequence = {};
        }
        std::optional<std::uint16_t>& last = m_lastSequence[frame->receiver];
        if (frame->receiver < 2) {
            QElapsedTimer& clock = m_lastIqClock[static_cast<std::size_t>(frame->receiver)];
            if (clock.isValid() && clock.elapsed() > kStreamPauseResyncMs)
                last.reset();   // the stream restarted after a pause; not loss
            clock.start();
        }
        if (last) {
            const std::uint16_t distance = static_cast<std::uint16_t>(frame->sequence - *last);
            if (distance > 1 && distance < 0x8000) {
                const std::uint32_t gap = distance - 1u;
                m_missing += gap;
                if (frame->receiver < 2) {
                    m_missingPerReceiver[static_cast<std::size_t>(frame->receiver)] += gap;
                }
                m_largestGap = std::max(m_largestGap, gap);
            }
        }
        last = frame->sequence;
        if (frame->receiver < 2) {
            ++m_iqPerReceiver[static_cast<std::size_t>(frame->receiver)];
            m_iqBytesPerReceiver[static_cast<std::size_t>(frame->receiver)] += bytes.size();
        }
        ++m_accepted;
        m_handler(*frame);
    }
    publishLinkCountersIfDue();
}

void SunSdrStream::publishLinkCountersIfDue()
{
    if (!m_gapWindow.due())
        return;
    const LinkGapWindow::Figures gaps = m_gapWindow.close();
    IRadioBackend::LinkStats c;
    c.rxBytes = static_cast<qint64>(m_rxBytes);
    c.txBytes = static_cast<qint64>(m_txBytes.load(std::memory_order_relaxed));
    c.rxPackets = m_accepted;
    c.rxPacketsLost = m_missing;
    // A one-way UDP stream: nothing the radio sends answers a specific
    // datagram of ours, so there is no round trip to time. -1 = not measured.
    c.rttMs = -1;
    c.gapMs = gaps.meanGapMs;
    c.gapMaxMs = gaps.maxGapMs;
    c.jitterMs = gaps.jitterMs;
    c.localEndpoint = QStringLiteral("%1:%2")
        .arg(m_socket->localAddress().toString()).arg(m_socket->localPort());
    // The radio's own breakdown: one IQ stream per physical receiver (RX2 only
    // once it has carried traffic) and the 0x1F telemetry, which has no
    // sequence number and so no measurable loss.
    for (int rx = 0; rx < 2; ++rx) {
        const auto i = static_cast<std::size_t>(rx);
        if (rx == 1 && m_iqPerReceiver[i] == 0)
            continue;
        c.streams.append({QStringLiteral("RX%1 IQ").arg(rx + 1),
                          static_cast<qint64>(m_iqBytesPerReceiver[i]),
                          m_iqPerReceiver[i],
                          static_cast<qint64>(m_missingPerReceiver[i])});
    }
    c.streams.append({QStringLiteral("Telemetry"), static_cast<qint64>(m_telemetryBytes),
                      m_telemetry, -1});
    emit linkCountersUpdated(c);
}

} // namespace AetherSDR::sunsdr
