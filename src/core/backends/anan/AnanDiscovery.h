// =================================================================
// src/core/backends/anan/AnanDiscovery.h  (AetherSunSDR)
// =================================================================
//
// openHPSDR Protocol 2 LAN discovery for the Orion MkII family, shaped
// to feed the same picker as every other family: it emits RadioInfo
// with family="anan". Mirrors sunsdr::SunSdrDiscovery (per-interface
// broadcast sweep plus unicast probe). AetherSunSDR-original; the wire
// facts are the TAPR gateware's (Ethernet/sdr_receive.v:80-107,
// Ethernet/sdr_send.v:177-181) via AnanProtocol.
//
// Modification history (AetherSunSDR):
//   2026-09-11 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code.
// =================================================================

#pragma once

#include "core/RadioDiscovery.h"

#include <QHash>
#include <QHostAddress>
#include <QObject>

class QTimer;
class QUdpSocket;

namespace AetherSDR::anan {

class AnanDiscovery final : public QObject {
    Q_OBJECT
public:
    explicit AnanDiscovery(QObject* parent = nullptr);
    ~AnanDiscovery() override;

    // Sweeps every intervalMs until a radio reports that another controller
    // owns it (status 0x03); from then on the sweep backs off to
    // kBusyIntervalMs, because a 2.2-series gateware answers discovery while
    // streaming and each answer costs that stream ~260 ms. The interval
    // returns to normal once no known radio is busy.
    void start(int intervalMs = 3000);
    void stop();
    void sweepNow();
    // Unicast probe, for Connect by IP and for a radio on a routed subnet.
    // `port` is the radio's general/command port (1024 on real hardware).
    void probe(const QHostAddress& address, quint16 port = 1024);
    [[nodiscard]] bool isRunning() const noexcept;

    // "AA:BB:CC:DD:EE:FF" — the settings-scope identity for this family,
    // as Hl2Discovery::macToSerial is for the HL2.
    static QString macToSerial(const std::array<std::uint8_t, 6>& mac);
    static bool serialToMac(const QString& serial, std::array<std::uint8_t, 6>& mac);

    // Write a static address (or 0.0.0.0 for DHCP) into the radio's EEPROM
    // and reset it: the Protocol 2 set-IP frame, broadcast on every IPv4
    // interface because the gateware ignores a unicast one. The radio then
    // disappears and comes back at the new address (or a DHCP lease). Uses
    // its own short-lived socket, so it works with or without a session.
    static bool broadcastSetIp(const std::array<std::uint8_t, 6>& mac,
                               const QHostAddress& ipv4, QString* error = nullptr);

signals:
    void radioDiscovered(const RadioInfo& info);
    void radioUpdated(const RadioInfo& info);
    void radioLost(const QString& serial);

private slots:
    void onReadyRead();
    void onSweepTimer();

private:
    struct Seen { RadioInfo info; int missedSweeps = 0; };
    void applySweepInterval();
    static constexpr int kBusyIntervalMs = 30000;
    QUdpSocket* m_socket = nullptr;
    QTimer* m_timer = nullptr;
    QHash<QString, Seen> m_seen;
    int m_intervalMs = 3000;
};

} // namespace AetherSDR::anan
