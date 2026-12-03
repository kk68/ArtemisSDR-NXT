// =================================================================
// src/core/backends/anan/AnanClient.cpp  (AetherSunSDR)
// =================================================================
// See AnanClient.h for provenance (NereusSDR P2RadioConnection -> Thetis
// ChannelMaster) and AnanProtocol.h for the verbatim upstream licences.
// =================================================================

#include "AnanClient.h"

#include "core/LogManager.h"

#include <QNetworkDatagram>
#include <QThread>
#include <QTimer>
#include <QUdpSocket>
#include <QVariant>

#include <algorithm>
#include <chrono>

#ifdef Q_OS_WIN
// winsock2.h pulls in windows.h, whose min/max function-like macros would
// otherwise break std::clamp below (same guard as SunSdrDiscovery.cpp).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <mstcpip.h>
// Documented value (Winsock SIO_UDP_CONNRESET = _WSAIOW(IOC_VENDOR, 12));
// some SDK headers gate it behind version macros the build does not set.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace AetherSDR::anan {

AnanClient::AnanClient(QObject* parent)
    : QObject(parent)
    , m_socket(new QUdpSocket(this))
    , m_keepAlive(new QTimer(this))
    , m_heartbeat(new QTimer(this))
    , m_connectWatchdog(new QTimer(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &AnanClient::onReadyRead);

    // From Thetis KeepAliveLoop network.c:1428 — timer fires every 500ms
    m_keepAlive->setInterval(kKeepAliveMs);
    connect(m_keepAlive, &QTimer::timeout, this, &AnanClient::onKeepAliveTick);

    // NereusSDR 3M-1a heartbeat, gated on MOX since 2026-07-27: Thetis
    // reaches CmdHighPriority only from SendStart, SendStop and per-control
    // changes, never periodically on receive (network.c [v2.10.3.15]).
    m_heartbeat->setInterval(kHeartbeatMs);
    m_heartbeat->setTimerType(Qt::PreciseTimer);
    connect(m_heartbeat, &QTimer::timeout, this, &AnanClient::onHeartbeatTick);

    m_connectWatchdog->setSingleShot(true);
    connect(m_connectWatchdog, &QTimer::timeout, this, &AnanClient::onConnectTimeout);

    m_streamWatch = new QTimer(this);
    m_streamWatch->setInterval(kStreamWatchMs);
    m_streamWatch->setTimerType(Qt::PreciseTimer);
    connect(m_streamWatch, &QTimer::timeout, this, &AnanClient::onStreamWatchTick);
    m_clock.start();
}

AnanClient::~AnanClient()
{
    if (m_running) {
        stop();
    }
}

bool AnanClient::isOpen() const noexcept
{
    return m_socket->state() == QAbstractSocket::BoundState;
}

quint16 AnanClient::localPort() const noexcept
{
    return m_socket->localPort();
}

bool AnanClient::open(quint16 localPort)
{
    close();
    // Thetis nativeInitMetis:203 binds any port; Zeus and NereusSDR ask for
    // 1025 first so a capture reads naturally, then fall back.
    if (!m_socket->bind(QHostAddress::AnyIPv4, localPort)
        && !(localPort != 0 && m_socket->bind(QHostAddress::AnyIPv4, 0))) {
        qCWarning(lcAnan) << "ANAN client: bind failed:" << m_socket->errorString();
        return false;
    }
    // From Thetis nativeInitMetis:163-194 — socket buffer sizing; NereusSDR
    // 2026-05-26 raised receive to 4 MB so a preemption stall does not drop
    // DDC packets (192 kHz is ~1.2 MB/s).
    m_socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, QVariant(0xfa000));
    m_socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, QVariant(0x400000));
#ifdef Q_OS_WIN
    // Zeus/NereusSDR lesson: a stray ICMP port-unreachable makes Windows
    // report WSAECONNRESET on the next receive and kills the IQ loop.
    {
        BOOL enable = FALSE;
        DWORD bytes = 0;
        WSAIoctl(static_cast<SOCKET>(m_socket->socketDescriptor()), SIO_UDP_CONNRESET,
                 &enable, sizeof(enable), nullptr, 0, &bytes, nullptr, nullptr);
    }
#endif
    return true;
}

void AnanClient::close()
{
    if (m_running) {
        stop();
    }
    m_socket->close();
}

bool AnanClient::start(const Endpoint& radio, const CommandState& initial)
{
    if (!isOpen() || radio.address.isNull()) {
        return false;
    }
    if (m_running) {
        stop();
    }
    m_radio = radio;
    m_state = initial;
    m_divActive = m_state.diversity;
    m_psActive = m_state.pureSignalRun;
    m_state.portBase = radio.portBase;
    m_state.watchdog = true;   // NereusSDR: the radio requires it for streaming
    m_seqGeneral = m_seqHighPriority = m_seqRx = m_seqTx = 0;
    m_lastIqSeq.fill(0);
    m_lastStatusSeq = 0;
    m_lastMicSeq = 0;
    m_stats = LinkStats{};
    m_gapWindow.reset();
    m_txBytes.store(0, std::memory_order_relaxed);
    m_sawIq = false;
    m_pendingAntennas = PendingAntennas{};

    // From Thetis SendStart() network.c:362-369
    m_running = true;          // prn->run = 1;
    m_state.running = true;
    sendGeneral();             // CmdGeneral();      //1024
    sendRxSpecific();          // CmdRx();           //1025
    sendTxSpecific();          // CmdTx();           //1026
    sendHighPriority();        // CmdHighPriority(); //1027

    // From Thetis StartAudioNative netInterface.c:83 — keepalive thread
    m_keepAlive->start();
    m_connectWatchdog->start(kConnectTimeoutMs);
    m_lastReclaimMs = -1;
    m_streamWatch->start();
    qCInfo(lcAnan) << "ANAN client: started toward" << radio.address.toString()
                   << "general port" << radio.generalPort << "base" << radio.portBase
                   << "from local port" << m_socket->localPort();
    return true;
}

void AnanClient::stop()
{
    m_streamWatch->stop();
    m_keepAlive->stop();
    m_heartbeat->stop();
    m_connectWatchdog->stop();
    if (!m_running) {
        return;
    }
    // NereusSDR 2026-05-22 / 2026-07-27: Thetis's disconnect is ONE
    // high-priority frame with run=0 and the other state carried forward,
    // with no other command traffic near it. Quiesce first so a keepalive
    // that was already queued is not re-latching the DDCs as they stop.
    QThread::msleep(kStopQuiesceMs);
    m_running = false;         // prn->run = 0;
    m_state.running = false;
    m_state.ptt = false;
    m_state.mox = false;
    sendHighPriority();        // From Thetis SendStop() network.c:372-376
    m_socket->flush();
    QThread::msleep(kStopDrainMs);
    qCInfo(lcAnan) << "ANAN client: stopped; IQ packets" << m_stats.iqPackets
                   << "sequence errors" << m_stats.iqSequenceErrors;
}

// ── Control ─────────────────────────────────────────────────────────────────

void AnanClient::setFrequencyCorrection(double factor)
{
    if (!(factor > 0.5) || !(factor < 1.5)) return;
    m_state.freqCorrectionFactor = factor;
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setDdcFrequency(int ddc, std::uint64_t hz)
{
    if (ddc < 0 || ddc >= kMaxDdc) {
        return;
    }
    m_state.rxFreqHz[static_cast<std::size_t>(ddc)] = hz;
    if (ddc == kPrimaryRxDdc && m_state.diversity) {
        // The pair follows the receiver: both DDCs on the one frequency,
        // ADC1's band-pass on the same band (pihpsdr new_protocol.c:973).
        m_state.rxFreqHz[0] = hz;
        m_state.rxFreqHz[1] = hz;
        m_state.hpfBitsAdc1 = alex::computeBpf1(static_cast<double>(hz) / 1e6);
    }
    if (ddc == kPrimaryRxDdc) {
        // From Thetis console.cs:6827-6837 setAlex1HPF [v2.10.3.15]: this
        // board carries the MkII band-pass bank, so the BPF1 table selects
        // ADC0's preselector.
        const double mhz = static_cast<double>(hz) / 1e6;
        m_state.hpfBits = alex::computeBpf1(mhz);
        // A receive frequency selects the RECEIVE low-pass only, and Thetis
        // cannot reach that write while keyed (console.cs:15487-15498
        // UpdateAlexTXFilter's `if (!_mox)`), so neither can we.
        if (!m_state.mox) {
            m_state.lpfBitsRx = alex::computeLpf(mhz);
        }
    }
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setSecondReceiverActive(bool on)
{
    m_secondReceiverActive = on;
    if (m_running) { sendHighPriority(); }
}

void AnanClient::setTxFrequency(std::uint64_t hz)
{
    m_state.txFreqHz = hz;
    // From Thetis console.cs:15464-15468 UpdateTXDDSFreq: the transmit
    // low-pass follows the TX frequency whether keyed or not.
    // Upstream inline attribution preserved verbatim (console.cs:15471):
    //   if (MOX)//[2.10.3.13]MW0LGE
    m_state.lpfBitsTx = alex::computeLpf(static_cast<double>(hz) / 1e6);
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setDiversityActive(bool on)
{
    m_divActive = on;
    m_state.diversity = on;
    resetIqSequence(0);
    resetIqSequence(1);
    const std::uint64_t hz = m_state.rxFreqHz[static_cast<std::size_t>(kPrimaryRxDdc)];
    if (on) {
        m_state.rxFreqHz[0] = hz;
        m_state.rxFreqHz[1] = hz;
        m_state.hpfBitsAdc1 = alex::computeBpf1(static_cast<double>(hz) / 1e6);
    } else {
        m_state.hpfBitsAdc1 = -1;   // mirror ADC0 again
    }
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setPureSignalActive(bool on)
{
    m_psActive = on;
    resetIqSequence(0);
    resetIqSequence(1);
    m_state.pureSignalRun = on;
    if (m_running) {
        sendTxSpecific();
        sendHighPriority();
    }
}

void AnanClient::setPureSignalFeedbackAtt(int dB)
{
    m_state.psFeedbackAttDb = std::clamp(dB, 0, 31);
    if (m_running) {
        sendTxSpecific();
        sendHighPriority();
    }
}

void AnanClient::setDdcAssignment(const DdcAssignment& assignment)
{
    applyAssignment(m_state, assignment);
    m_lastIqSeq.fill(0);   // enables changed: the radio's counters did not stop
    if (m_running) {
        sendRxSpecific();
    }
}

void AnanClient::setStepAttenuator(int adc, int dB)
{
    if (adc < 0 || adc > 2) {
        return;
    }
    m_state.rxStepAttn[static_cast<std::size_t>(adc)] = std::clamp(dB, 0, 31);
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setPreamp(bool on)
{
    m_state.rxPreamp[0] = on;
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setAntennas(int rxAntenna, int txAntenna, int rxOnlyAntenna, bool rxOut)
{
    m_pendingAntennas = PendingAntennas{true, rxAntenna, txAntenna, rxOnlyAntenna, rxOut};
    if (m_state.mox) {
        // Zeus/NereusSDR: relay words are never hot-switched under RF; the
        // request lands on unkey (see setPtt).
        return;
    }
    applyPendingAntennas();
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::applyPendingAntennas()
{
    if (!m_pendingAntennas.pending) {
        return;
    }
    m_state.rxAntenna = m_pendingAntennas.rx;
    m_state.txAntenna = m_pendingAntennas.tx;
    m_state.rxOnlyAntenna = m_pendingAntennas.rxOnly;
    m_state.rxOut = m_pendingAntennas.rxOut;
    m_pendingAntennas.pending = false;
}

void AnanClient::setDrive(int level)
{
    m_state.driveLevel = std::clamp(level, 0, 255);
    if (m_running) {
        sendHighPriority();
    }
}

void AnanClient::setPaEnabled(bool on)
{
    m_state.paEnabled = on;
    if (m_running) {
        sendGeneral();
        // The TX-specific packet carries the keyed ADC attenuation that
        // follows the PA state (composeTxSpecific), so it must reach the
        // radio before PTT does; the session enables the PA before keying.
        sendTxSpecific();
    }
}

void AnanClient::setPtt(bool on)
{
    if (m_state.ptt == on) {
        return;   // idempotent; the grace window covers a lost MOX-off frame
    }
    m_state.ptt = on;
    m_state.mox = on;
    // Evidence for the bench: what the keyed high-priority packet carries
    // for the receivers (composeHighPriority parks both at 31 dB with the
    // PA enabled) and the TX-specific keyed attenuation the gateware
    // applies on PTT (composeTxSpecific).
    {
        std::array<std::uint8_t, kHighPriorityPacketSize> hp{};
        composeHighPriority(m_state, hp);
        std::array<std::uint8_t, kTxSpecificPacketSize> tx{};
        composeTxSpecific(m_state, tx);
        qCInfo(lcAnan) << "ANAN client: PTT" << (on ? "on" : "off")
                       << "PA" << (m_state.paEnabled ? "enabled" : "disabled")
                       << "drive" << m_state.driveLevel
                       << "ADC0/ADC1 att (HP 1443/1442)" << int(hp[1443]) << int(hp[1442])
                       << "keyed att (TX 59/58)" << int(tx[59]) << int(tx[58])
                       << "Alex0" << Qt::hex << buildAlex0(m_state) << "Alex1" << buildAlex1(m_state) << Qt::dec;
    }
    if (on) {
        if (m_running) {
            m_heartbeat->start();
        }
    } else {
        // NereusSDR PR #306: keep the heartbeat repeating MOX-off for a
        // bounded, monotonic window so one lost datagram cannot leave the
        // transmitter keyed.
        m_pttOffGrace = QDeadlineTimer(std::chrono::milliseconds(kPttOffGraceMs), Qt::PreciseTimer);
        applyPendingAntennas();
    }
    if (m_running) {
        sendHighPriority();   // immediate emit on state change
    }
}

void AnanClient::update(const std::function<void(CommandState&)>& mutate, unsigned packets)
{
    mutate(m_state);
    // Never let a caller flip the wire-critical bits by the back door.
    m_state.running = m_running;
    if (!m_running) {
        return;
    }
    if (packets & General)      sendGeneral();
    if (packets & RxSpecific)   sendRxSpecific();
    if (packets & TxSpecific)   sendTxSpecific();
    if (packets & HighPriority) sendHighPriority();
}

bool AnanClient::withinPttOffGrace() const
{
    return !m_pttOffGrace.hasExpired();
}

// ── Timers ──────────────────────────────────────────────────────────────────

void AnanClient::onKeepAliveTick()
{
    // From Thetis network.c:1436: if (prn->run && prn->wdt) CmdGeneral();
    // Any C&C packet resets the gateware deadman (Orion.v:855-871); the
    // general packet is the one Thetis chooses.
    if (m_running) {
        sendGeneral();
    }
}

void AnanClient::onStreamWatchTick()
{
    // Only once the stream has run: before the first frame the connect
    // watchdog owns the wait. Keyed, the 100 ms high-priority heartbeat
    // already re-asserts us, and TX command traffic is left alone.
    if (!m_running || !m_sawIq || m_state.ptt || m_stats.lastIqMs < 0)
        return;
    const qint64 now = m_clock.elapsed();
    const qint64 silentMs = now - m_stats.lastIqMs;
    // A fresh dropout only: past kReclaimWindowMs the radio is gone (power,
    // cable) rather than diverted, and the 500 ms keepalive carries on alone.
    if (silentMs < kStreamSilenceMs || silentMs > kReclaimWindowMs)
        return;
    if (m_lastReclaimMs >= 0 && now - m_lastReclaimMs < kReclaimRetryMs)
        return;
    m_lastReclaimMs = now;
    ++m_stats.streamReclaims;
    sendGeneral();
    if (!m_reclaimLogClock.isValid() || m_reclaimLogClock.elapsed() >= 5000) {
        m_reclaimLogClock.restart();
        qCInfo(lcAnan) << "ANAN client: DDC stream silent for" << silentMs
                       << "ms, sent General to reclaim it (reclaims this session"
                       << m_stats.streamReclaims << ")";
    }
}

void AnanClient::onHeartbeatTick()
{
    if (!m_running) {
        m_heartbeat->stop();
        return;
    }
    if (!m_state.ptt && !withinPttOffGrace()) {
        m_heartbeat->stop();
        return;
    }
    sendHighPriority();
}

void AnanClient::onConnectTimeout()
{
    if (m_running && !m_sawIq) {
        qCWarning(lcAnan) << "ANAN client: no DDC frame within" << kConnectTimeoutMs << "ms";
        emit connectTimedOut();
    }
}

// ── Sending ─────────────────────────────────────────────────────────────────

AnanClient::NativeDucSender AnanClient::nativeDucSender() const
{
    NativeDucSender sender;
    if (!m_socket || m_socket->state() != QAbstractSocket::BoundState
        || m_radio.address.protocol() != QAbstractSocket::IPv4Protocol) {
        return sender;
    }
    sender.descriptor = m_socket->socketDescriptor();
    sender.ipv4 = m_radio.address.toIPv4Address();
    sender.port = static_cast<quint16>(m_radio.portBase + 4);   // 1029: DUC IQ
    sender.sentBytes = &m_txBytes;
    return sender;
}

bool AnanClient::NativeDucSender::send(const std::uint8_t* data, std::size_t size) const noexcept
{
    if (!valid()) {
        return false;
    }
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(ipv4);
#ifdef Q_OS_WIN
    const int sent = ::sendto(static_cast<SOCKET>(descriptor),
                              reinterpret_cast<const char*>(data), static_cast<int>(size), 0,
                              reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#else
    const ssize_t sent = ::sendto(static_cast<int>(descriptor), data, size, 0,
                                  reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#endif
    const bool ok = sent == static_cast<decltype(sent)>(size);
    if (ok && sentBytes)
        sentBytes->fetch_add(size, std::memory_order_relaxed);
    return ok;
}

void AnanClient::sendTo(const std::uint8_t* data, std::size_t size, int radioPort)
{
    const qint64 sent = m_socket->writeDatagram(reinterpret_cast<const char*>(data),
                                                static_cast<qsizetype>(size), m_radio.address,
                                                static_cast<quint16>(radioPort));
    if (sent > 0)
        m_txBytes.fetch_add(static_cast<std::uint64_t>(sent), std::memory_order_relaxed);
}

// Independent sequence counter per destination port: a shared counter makes
// the first high-priority packet arrive at seq >= 2 and the radio silently
// drops the stream (Zeus Protocol2Client.cs:375-384; High_Priority_CC.v:160-181).
void AnanClient::sendGeneral()
{
    std::array<std::uint8_t, kGeneralPacketSize> buf{};
    composeGeneral(m_state, buf);
    stampSequence(buf.data(), m_seqGeneral++);
    sendTo(buf.data(), buf.size(), m_radio.generalPort);
}

void AnanClient::sendHighPriority()
{
    std::array<std::uint8_t, kHighPriorityPacketSize> buf{};
    CommandState wireState = m_state;
    if (m_secondReceiverActive && !m_state.mox) {
        // Two DDCs share ADC0. The MkII BPF must pass both windows; bypass
        // only when their filter selections differ (BPF bypass 0x20, existing
        // Thetis/Nereus computeBpf1 table). RX LPF follows the higher window.
        // TX and PureSignal retain their established filter routing.
        const double firstMhz = static_cast<double>(m_state.rxFreqHz[2]) / 1.e6;
        const double secondMhz = static_cast<double>(m_state.rxFreqHz[3]) / 1.e6;
        if (alex::computeBpf1(firstMhz) != alex::computeBpf1(secondMhz)) {
            wireState.hpfBits = 0x20;
        }
        wireState.lpfBitsRx = alex::computeLpf(std::max(firstMhz, secondMhz));
    }
    if (m_state.mox && m_state.pureSignalRun
        && alex::computeBpf1(static_cast<double>(m_state.txFreqHz) / 1.e6)
            != alex::computeBpf1(static_cast<double>(m_state.rxFreqHz[2]) / 1.e6)) {
        // Cross-band TX must not feed PureSignal through RX1's wrong-band BPF.
        // Reuse the established PS bypass command (Thetis console.cs,
        // setBPF1ForOrionIISaturn; Nereus P2RadioConnection.cpp:2477-2490,
        // efd88e69). Keep the saved receive selection intact for unkey.
        wireState.hpfBits = 0x20;
    }
    composeHighPriority(wireState, buf);
    stampSequence(buf.data(), m_seqHighPriority++);
    sendTo(buf.data(), buf.size(), m_radio.portBase + 2);   // 1027
}

void AnanClient::sendRxSpecific()
{
    std::array<std::uint8_t, kRxSpecificPacketSize> buf{};
    composeRxSpecific(m_state, buf);
    stampSequence(buf.data(), m_seqRx++);
    sendTo(buf.data(), buf.size(), m_radio.portBase + 0);   // 1025
}

void AnanClient::sendTxSpecific()
{
    std::array<std::uint8_t, kTxSpecificPacketSize> buf{};
    composeTxSpecific(m_state, buf);
    stampSequence(buf.data(), m_seqTx++);
    sendTo(buf.data(), buf.size(), m_radio.portBase + 1);   // 1026
}

// ── Receiving ───────────────────────────────────────────────────────────────

// From Thetis ReadUDPFrame:514-637: portIdx = source port - base, then a
// switch over the stream family.
void AnanClient::onReadyRead()
{
    m_gapWindow.onWakeup();
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        const QByteArray data = datagram.data();
        if (data.isEmpty()) {
            continue;   // Windows loopback echo of our own sends
        }
        const auto bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(data.constData()),
            static_cast<std::size_t>(data.size()));
        m_stats.bytesReceived += bytes.size();
        const int portIdx = datagram.senderPort() - m_radio.portBase;
        if (portIdx == 0) {                                   // 1025 status
            handleStatus(bytes);
        } else if (portIdx == 1) {                            // 1026 mic
            handleMic(bytes);
        } else if (portIdx >= 10 && portIdx < 10 + kMaxDdc) { // 1035.. DDC IQ
            handleIq(bytes, portIdx - 10);
        }
        // 1027..1034 wideband: not consumed yet.
    }
    publishLinkCountersIfDue();
}

void AnanClient::publishLinkCountersIfDue()
{
    if (!m_running || !m_gapWindow.due())
        return;
    const LinkGapWindow::Figures gaps = m_gapWindow.close();
    IRadioBackend::LinkStats c;
    c.rxBytes = static_cast<qint64>(m_stats.bytesReceived);
    c.txBytes = static_cast<qint64>(m_txBytes.load(std::memory_order_relaxed));
    c.rxPackets = m_stats.iqPackets + m_stats.statusPackets + m_stats.micPackets;
    c.rxPacketsLost = m_stats.iqPacketsMissing;
    // Protocol 2 streams both ways on a clock; no reply answers a specific
    // frame of ours, so there is no round trip to time. -1 = not measured.
    c.rttMs = -1;
    c.gapMs = gaps.meanGapMs;
    c.gapMaxMs = gaps.maxGapMs;
    c.jitterMs = gaps.jitterMs;
    c.localEndpoint = QStringLiteral("%1:%2")
        .arg(m_socket->localAddress().toString()).arg(m_socket->localPort());
    // The radio's own breakdown: each DDC that has carried IQ this session,
    // then the high-priority status and mic channels (all sequenced).
    for (int ddc = 0; ddc < kMaxDdc; ++ddc) {
        const auto i = static_cast<std::size_t>(ddc);
        if (m_stats.ddcPackets[i] == 0)
            continue;
        c.streams.append({QStringLiteral("DDC%1 IQ").arg(ddc),
                          static_cast<qint64>(m_stats.ddcBytes[i]), m_stats.ddcPackets[i],
                          static_cast<qint64>(m_stats.ddcMissing[i])});
    }
    c.streams.append({QStringLiteral("Status"), static_cast<qint64>(m_stats.statusBytes),
                      m_stats.statusPackets, static_cast<qint64>(m_stats.statusPacketsMissing)});
    if (m_stats.micPackets > 0) {
        c.streams.append({QStringLiteral("Mic"), static_cast<qint64>(m_stats.micBytes),
                          m_stats.micPackets, static_cast<qint64>(m_stats.micPacketsMissing)});
    }
    emit linkCountersUpdated(c);
}

void AnanClient::trackIqSequence(int ddc)
{
    // From Thetis ReadUDPFrame:619-626 — sequence error detection
    std::uint32_t& last = m_lastIqSeq[static_cast<std::size_t>(ddc)];
    const std::uint32_t seq = m_iqScratch.sequence;
    if (seq != last + 1 && seq != 0 && last != 0) {
        ++m_stats.iqSequenceErrors;
        // Forward gaps only: a reordered or repeated frame skipped nothing.
        const std::uint32_t skipped = seq - (last + 1);
        if (skipped < 0x80000000u) {
            m_stats.iqPacketsMissing += skipped;
            m_stats.ddcMissing[static_cast<std::size_t>(ddc)] += skipped;
        }
        emit sequenceErrorsChanged(m_stats.iqSequenceErrors);
        // Once a second at most: enough to see a dropout pattern in the log
        // without the log becoming the dropout.
        if (!m_seqErrorLogClock.isValid() || m_seqErrorLogClock.elapsed() >= 1000) {
            m_seqErrorLogClock.restart();
            qCInfo(lcAnan) << "ANAN client: DDC" << ddc << "sequence gap: expected"
                           << (last + 1) << "got" << seq << "total errors"
                           << m_stats.iqSequenceErrors;
        }
    }
    last = seq;
}

void AnanClient::handleIq(std::span<const std::uint8_t> packet, int ddc)
{
    if (!decodeDdcIqPacket(packet, m_iqScratch)) {
        return;
    }
    trackIqSequence(ddc);   // pair frames count too: a remote dropout hits them first
    // A diversity-only session has no DDC2: pair IQ also establishes liveness.
    ++m_stats.iqPackets;
    ++m_stats.ddcPackets[static_cast<std::size_t>(ddc)];
    m_stats.ddcBytes[static_cast<std::size_t>(ddc)] += packet.size();
    m_stats.lastIqMs = m_clock.elapsed();
    if (!m_sawIq) {
        m_sawIq = true;
        m_connectWatchdog->stop();
        qCInfo(lcAnan) << "ANAN client: first DDC frame on DDC" << ddc;
        emit firstIqReceived();
    }
    // PureSignal: DDC0 carries DDC0 (PA feedback) and DDC1 (exciter
    // reference, the DAC loopback on ADC index 2) interleaved sample by
    // sample. pihpsdr process_ps_iq_data hands (DDC1, DDC0) to the
    // calibrator; so do we.
    if (ddc == 0 && (m_psActive || m_divActive)) {
        const int pairs = m_iqScratch.samples / 2;
        m_psSplit.resize(static_cast<std::size_t>(m_iqScratch.samples) * 2);
        deinterleaveSyncStreams(m_iqScratch, 2, m_psSplit);
        if (m_psActive) {
            if (m_psHandler && pairs > 0) {
                m_psHandler(m_psSplit.data() + static_cast<std::size_t>(pairs) * 2,   // DDC1
                            m_psSplit.data(),                                          // DDC0
                            pairs);
            }
        } else if (m_divHandler && pairs > 0) {
            // Diversity: (ADC0 = DDC0, ADC1 = DDC1) to the combiner.
            m_divHandler(m_psSplit.data(),
                         m_psSplit.data() + static_cast<std::size_t>(pairs) * 2,
                         pairs);
        }
        return;
    }
    if (m_iqHandler) {
        m_iqHandler(ddc, m_iqScratch.iq.data(), m_iqScratch.samples);
    }
}

void AnanClient::handleStatus(std::span<const std::uint8_t> packet)
{
    const auto status = decodeStatusPacket(packet);
    if (!status) {
        return;
    }
    if (status->sequence != m_lastStatusSeq + 1 && status->sequence != 0 && m_lastStatusSeq != 0) {
        ++m_stats.statusSequenceErrors;
        const std::uint32_t skipped = status->sequence - (m_lastStatusSeq + 1);
        if (skipped < 0x80000000u)
            m_stats.statusPacketsMissing += skipped;
    }
    m_lastStatusSeq = status->sequence;
    ++m_stats.statusPackets;
    m_stats.statusBytes += packet.size();
    emit statusReceived(*status);
}

void AnanClient::handleMic(std::span<const std::uint8_t> packet)
{
    std::uint32_t sequence = 0;
    std::array<float, kMicSamplesPerPacket> samples{};
    if (!decodeMicPacket(packet, sequence, samples)) {
        return;
    }
    if (sequence != m_lastMicSeq + 1 && sequence != 0 && m_lastMicSeq != 0) {
        const std::uint32_t skipped = sequence - (m_lastMicSeq + 1);
        if (skipped < 0x80000000u)
            m_stats.micPacketsMissing += skipped;
    }
    m_lastMicSeq = sequence;
    ++m_stats.micPackets;
    m_stats.micBytes += packet.size();
    emit micReceived(samples);
}

} // namespace AetherSDR::anan
