#include "SunSdrDiscovery.h"

#include "SunSdrProtocol.h"

#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QTimer>
#include <QUdpSocket>

namespace AetherSDR::sunsdr {

SunSdrDiscovery::SunSdrDiscovery(QObject* parent)
    : QObject(parent), m_socket(new QUdpSocket(this)), m_timer(new QTimer(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &SunSdrDiscovery::onReadyRead);
    connect(m_timer, &QTimer::timeout, this, &SunSdrDiscovery::onSweepTimer);
}

SunSdrDiscovery::~SunSdrDiscovery() = default;

bool SunSdrDiscovery::isRunning() const noexcept { return m_timer->isActive(); }

void SunSdrDiscovery::start(int intervalMs)
{
    stop();
    if (!m_socket->bind(QHostAddress::AnyIPv4, 0,
                        QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
        return;
    m_timer->start(intervalMs);
    sweepNow();
}

void SunSdrDiscovery::stop()
{
    m_timer->stop();
    m_socket->close();
}

void SunSdrDiscovery::sweepNow()
{
    const auto bytes = discoveryQuery();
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
            m_socket->writeDatagram(query, entry.broadcast(), kControlPort);
            sentDirected = true;
        }
    }
    if (!sentDirected)
        m_socket->writeDatagram(query, QHostAddress::Broadcast, kControlPort);
}

void SunSdrDiscovery::onSweepTimer()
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
    sweepNow();
}

void SunSdrDiscovery::onReadyRead()
{
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        const QByteArray payload = datagram.data();
        const auto bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(payload.constData()),
            static_cast<std::size_t>(payload.size()));
        const auto decoded = decodeDiscoveryReply(bytes);
        if (!decoded || datagram.senderAddress().protocol() != QAbstractSocket::IPv4Protocol)
            continue;

        RadioInfo info;
        info.family = QStringLiteral("sunsdr2dx");
        info.name = QStringLiteral("SunSDR2 DX");
        info.model = QStringLiteral("SunSDR2 DX");
        info.serial = QString::fromStdString(decoded->serial());
        // Sender address is authoritative. The embedded address remains parser
        // evidence but cannot redirect a connection to a different host.
        info.address = datagram.senderAddress();
        info.port = decoded->controlPort != 0 ? decoded->controlPort : kControlPort;
        // This discovery reply contains no proven client-occupancy indicator.
        // Connection success/failure is decided by the acknowledged control
        // handshake, not by the unrelated flags/version word at offset 20.
        info.inUse = false;
        info.status = QStringLiteral("Available");
        info.multiFlexEnabled = false;

        auto it = m_seen.find(info.serial);
        if (it == m_seen.end()) {
            m_seen.insert(info.serial, Seen{info, 0});
            emit radioDiscovered(info);
        } else {
            const bool changed = it->info.address != info.address
                              || it->info.inUse != info.inUse;
            it->info = info;
            it->missedSweeps = 0;
            if (changed) emit radioUpdated(info);
        }
    }
}

} // namespace AetherSDR::sunsdr
