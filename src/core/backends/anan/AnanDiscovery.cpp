// =================================================================
// src/core/backends/anan/AnanDiscovery.cpp  (AetherSunSDR)
// =================================================================
// See AnanDiscovery.h.
// =================================================================

#include "AnanDiscovery.h"

#include "AnanProtocol.h"
#include "core/LogManager.h"

#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>

namespace AetherSDR::anan {

AnanDiscovery::AnanDiscovery(QObject* parent)
    : QObject(parent), m_socket(new QUdpSocket(this)), m_timer(new QTimer(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &AnanDiscovery::onReadyRead);
    connect(m_timer, &QTimer::timeout, this, &AnanDiscovery::onSweepTimer);
}

AnanDiscovery::~AnanDiscovery() = default;

bool AnanDiscovery::isRunning() const noexcept { return m_timer->isActive(); }

bool AnanDiscovery::serialToMac(const QString& serial, std::array<std::uint8_t, 6>& mac)
{
    const QStringList parts = serial.trimmed().split(QLatin1Char(':'));
    if (parts.size() != 6) return false;
    for (int i = 0; i < 6; ++i) {
        bool ok = false;
        const int v = parts[i].toInt(&ok, 16);
        if (!ok || v < 0 || v > 255) return false;
        mac[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v);
    }
    return true;
}

bool AnanDiscovery::broadcastSetIp(const std::array<std::uint8_t, 6>& mac,
                                   const QHostAddress& ipv4, QString* error)
{
    if (ipv4.protocol() != QAbstractSocket::IPv4Protocol) {
        if (error) *error = QStringLiteral("not an IPv4 address");
        return false;
    }
    const auto bytes = setIpRequest(mac, ipv4.toIPv4Address());
    const QByteArray frame(reinterpret_cast<const char*>(bytes.data()),
                           static_cast<qsizetype>(bytes.size()));
    QUdpSocket socket;
    if (!socket.bind(QHostAddress::AnyIPv4, 0,
                     QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        if (error) *error = socket.errorString();
        return false;
    }
    int sent = 0;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)
            || !(iface.flags() & QNetworkInterface::CanBroadcast))
            continue;
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol
                || entry.broadcast().isNull())
                continue;
            if (socket.writeDatagram(frame, entry.broadcast(), kDiscoveryPort) == frame.size()) ++sent;
        }
    }
    if (socket.writeDatagram(frame, QHostAddress::Broadcast, kDiscoveryPort) == frame.size()) ++sent;
    socket.waitForBytesWritten(200);
    if (sent == 0) {
        if (error) *error = QStringLiteral("no interface accepted the broadcast");
        return false;
    }
    qCInfo(lcAnan) << "ANAN discovery: set-IP broadcast for" << macToSerial(mac)
                   << "->" << ipv4.toString() << "on" << sent << "interface(s)";
    return true;
}

QString AnanDiscovery::macToSerial(const std::array<std::uint8_t, 6>& mac)
{
    QString serial;
    for (std::size_t i = 0; i < mac.size(); ++i) {
        if (i != 0) serial += QLatin1Char(':');
        serial += QStringLiteral("%1").arg(mac[i], 2, 16, QLatin1Char('0')).toUpper();
    }
    return serial;
}

void AnanDiscovery::start(int intervalMs)
{
    stop();
    if (!m_socket->bind(QHostAddress::AnyIPv4, 0,
                        QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        qCWarning(lcAnan) << "ANAN discovery: bind failed:" << m_socket->errorString();
        return;
    }
    m_intervalMs = intervalMs;
    m_timer->start(intervalMs);
    sweepNow();
}

void AnanDiscovery::applySweepInterval()
{
    bool anyBusy = false;
    for (auto it = m_seen.cbegin(); it != m_seen.cend(); ++it) {
        anyBusy = anyBusy || it->info.inUse;
    }
    const int wanted = anyBusy ? std::max(m_intervalMs, kBusyIntervalMs) : m_intervalMs;
    if (m_timer->isActive() && m_timer->interval() != wanted) {
        m_timer->start(wanted);
    }
}

void AnanDiscovery::stop()
{
    m_timer->stop();
    m_socket->close();
}

void AnanDiscovery::sweepNow()
{
    const auto bytes = discoveryRequest();
    const QByteArray query(reinterpret_cast<const char*>(bytes.data()),
                           static_cast<qsizetype>(bytes.size()));
    bool sentDirected = false;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)
            || !(iface.flags() & QNetworkInterface::CanBroadcast))
            continue;
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol
                || entry.broadcast().isNull())
                continue;
            m_socket->writeDatagram(query, entry.broadcast(), kDiscoveryPort);
            sentDirected = true;
        }
    }
    if (!sentDirected)
        m_socket->writeDatagram(query, QHostAddress::Broadcast, kDiscoveryPort);
}

void AnanDiscovery::probe(const QHostAddress& address, quint16 port)
{
    if (m_socket->state() != QAbstractSocket::BoundState
        && !m_socket->bind(QHostAddress::AnyIPv4, 0,
                           QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        qCWarning(lcAnan) << "ANAN discovery: bind failed:" << m_socket->errorString();
        return;
    }
    const auto bytes = discoveryRequest();
    m_socket->writeDatagram(reinterpret_cast<const char*>(bytes.data()),
                            static_cast<qsizetype>(bytes.size()), address, port);
}

void AnanDiscovery::onSweepTimer()
{
    QList<QString> lost;
    for (auto it = m_seen.begin(); it != m_seen.end(); ++it) {
        if (++it->missedSweeps >= 3)
            lost.push_back(it.key());
    }
    for (const QString& serial : lost) {
        m_seen.remove(serial);
        emit radioLost(serial);
    }
    applySweepInterval();
    sweepNow();
}

void AnanDiscovery::onReadyRead()
{
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        const QByteArray payload = datagram.data();
        const auto bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(payload.constData()),
            static_cast<std::size_t>(payload.size()));
        const auto reply = parseDiscoveryReply(bytes);
        if (!reply || datagram.senderAddress().protocol() != QAbstractSocket::IPv4Protocol)
            continue;

        RadioInfo info;
        // Saturn board 0x0a is the upstream G2 backend; keep Orion on our backend.
        const bool g2 = reply->boardType == 0x0a;
        info.family = g2 ? QStringLiteral("anang2") : QStringLiteral("anan");
        info.model = reply->isOrionMkII()
            ? QStringLiteral("ANAN-7000DLE")
            : QStringLiteral("openHPSDR P2 board %1").arg(reply->boardType);
        if (g2) { info.model = QStringLiteral("ANAN-G2"); }
        info.name = info.model;
        info.serial = macToSerial(reply->mac);
        // FW code version 22 beta 3 reads "2.2.3", as Thetis shows it.
        info.version = QStringLiteral("%1.%2.%3")
            .arg(reply->codeVersion / 10).arg(reply->codeVersion % 10).arg(reply->betaVersion);
        if (g2) { info.version = QString::number(reply->codeVersion); }
        info.versionLabel = QStringLiteral("FW");
        // Sender address is authoritative; the reply carries no address.
        info.address = datagram.senderAddress();
        info.port = datagram.senderPort();
        // Status 0x03 is a radio already streaming to another controller.
        // Two controllers make every Alex relay chatter, so the picker must
        // show it as in use and connect must refuse it.
        info.inUse = reply->isRunning();
        info.status = info.inUse ? QStringLiteral("In_Use") : QStringLiteral("Available");
        info.multiFlexEnabled = false;

        auto it = m_seen.find(info.serial);
        if (it == m_seen.end()) {
            m_seen.insert(info.serial, Seen{info, 0});
            emit radioDiscovered(info);
        } else {
            const bool changed = it->info.address != info.address
                              || it->info.inUse != info.inUse
                              || it->info.version != info.version;
            it->info = info;
            it->missedSweeps = 0;
            if (changed) emit radioUpdated(info);
        }
        applySweepInterval();
    }
}

} // namespace AetherSDR::anan
