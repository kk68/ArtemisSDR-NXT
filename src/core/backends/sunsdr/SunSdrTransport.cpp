#include "SunSdrTransport.h"

#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>

namespace AetherSDR::sunsdr {

SunSdrTransport::SunSdrTransport(QObject* parent)
    : QObject(parent), m_socket(new QUdpSocket(this)), m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    connect(m_socket, &QUdpSocket::readyRead, this, &SunSdrTransport::onReadyRead);
    connect(m_timer, &QTimer::timeout, this, &SunSdrTransport::onTimeout);
}

SunSdrTransport::~SunSdrTransport() = default;

bool SunSdrTransport::open(const QHostAddress& radio, quint16 port)
{
    if (isPending() || radio.protocol() != QAbstractSocket::IPv4Protocol || port == 0) {
        return false;
    }
    m_socket->close();
    if (!m_socket->bind(QHostAddress::AnyIPv4, 0)) {
        return false;
    }
    m_radio = radio;
    m_port = port;
    m_probeArmed = false;
    m_lastRttMs = -1;
    m_rttAge.invalidate();
    m_probesSent = 0;
    m_probeReplies = 0;
    return true;
}

void SunSdrTransport::close()
{
    if (isPending()) {
        finish(false, "SunSDR transport closed while a command was pending");
    }
    m_socket->close();
    m_radio.clear();
}

bool SunSdrTransport::isOpen() const noexcept
{
    return m_socket->state() == QAbstractSocket::BoundState && !m_radio.isNull();
}

bool SunSdrTransport::isPending() const noexcept { return bool(m_completion); }

bool SunSdrTransport::send(Command command, std::uint32_t receiver,
                           std::span<const std::uint8_t> payload,
                           Completion completion, int timeoutMs, int attempts)
{
    if (!isOpen() || isPending() || !completion || timeoutMs < 1 || attempts < 1) {
        return false;
    }
    const std::vector<std::uint8_t> encoded = encodeCommand(command, receiver, payload);
    if (encoded.empty()) {
        return false;
    }
    m_datagram = QByteArray(reinterpret_cast<const char*>(encoded.data()),
                            static_cast<qsizetype>(encoded.size()));
    m_pendingCommand = command;
    m_completion = std::move(completion);
    m_timeoutMs = timeoutMs;
    m_attemptLimit = attempts;
    m_attempt = 0;
    sendAttempt();
    return true;
}

bool SunSdrTransport::sendUnacknowledged(Command command, std::uint32_t receiver,
                                         std::span<const std::uint8_t> payload)
{
    if (!isOpen() || isPending())
        return false;
    const std::vector<std::uint8_t> encoded = encodeCommand(command, receiver, payload);
    if (encoded.empty())
        return false;
    const QByteArray datagram(reinterpret_cast<const char*>(encoded.data()),
                              static_cast<qsizetype>(encoded.size()));
    const bool sent = m_socket->writeDatagram(datagram, m_radio, m_port) == datagram.size();
    if (sent && (command == Command::Keepalive || command == Command::StateRepeat))
        armProbe(command);
    return sent;
}

void SunSdrTransport::armProbe(Command command)
{
    // The keepalive goes out right after the state repeat; time the latest.
    m_probeCommand = command;
    m_probeArmed = true;
    m_probeClock.start();
    ++m_probesSent;
}

bool SunSdrTransport::consumeProbeReply(const QByteArray& data)
{
    if (!m_probeArmed)
        return false;
    if (m_probeClock.elapsed() > 1000) {
        m_probeArmed = false;   // too late to be this probe's answer
        return false;
    }
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(data.constData()),
        static_cast<std::size_t>(data.size()));
    const std::optional<CommandReply> reply = decodeCommandReply(bytes);
    if (!reply || reply->command != m_probeCommand)
        return false;
    m_lastRttMs = static_cast<int>((m_probeClock.nsecsElapsed() + 500'000) / 1'000'000);
    m_rttAge.start();
    m_probeArmed = false;
    ++m_probeReplies;
    return true;
}

bool SunSdrTransport::sendEncodedUnacknowledged(
    std::span<const std::uint8_t> datagram)
{
    if (!isOpen() || isPending() || datagram.empty()) {
        return false;
    }
    const QByteArray bytes(reinterpret_cast<const char*>(datagram.data()),
                           static_cast<qsizetype>(datagram.size()));
    return m_socket->writeDatagram(bytes, m_radio, m_port) == bytes.size();
}

void SunSdrTransport::sendAttempt()
{
    ++m_attempt;
    if (m_socket->writeDatagram(m_datagram, m_radio, m_port) != m_datagram.size()) {
        finish(false, m_socket->errorString().toStdString());
        return;
    }
    m_timer->start(m_timeoutMs);
}

void SunSdrTransport::onTimeout()
{
    if (m_attempt < m_attemptLimit) {
        sendAttempt();
        return;
    }
    finish(false, "SunSDR command acknowledgement timed out");
}

void SunSdrTransport::onReadyRead()
{
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        if (datagram.senderAddress() != m_radio || datagram.senderPort() != m_port) {
            continue;
        }
        const QByteArray data = datagram.data();
        if (consumeProbeReply(data) || !isPending()) {
            continue;
        }
        const auto bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(data.constData()),
            static_cast<std::size_t>(data.size()));
        const std::optional<CommandReply> reply = decodeCommandReply(bytes);
        if (!reply || reply->command != m_pendingCommand) {
            continue;
        }
        if (reply->status != 1) {
            finish(false, "SunSDR rejected the command");
            continue;
        }
        finish(true);
    }
}

void SunSdrTransport::finish(bool success, std::string error)
{
    m_timer->stop();
    Completion completion = std::move(m_completion);
    m_datagram.clear();
    m_attempt = 0;
    if (completion) {
        completion(success, std::move(error));
    }
}

} // namespace AetherSDR::sunsdr
