#pragma once

#include "SunSdrProtocol.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>

#include <functional>
#include <span>
#include <string>

class QTimer;
class QUdpSocket;

namespace AetherSDR::sunsdr {

class SunSdrTransport final : public QObject {
    Q_OBJECT
public:
    using Completion = std::function<void(bool, std::string)>;

    explicit SunSdrTransport(QObject* parent = nullptr);
    ~SunSdrTransport() override;

    bool open(const QHostAddress& radio, quint16 port = kControlPort);
    void close();
    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] bool isPending() const noexcept;
    bool send(Command command, std::uint32_t receiver,
              std::span<const std::uint8_t> payload, Completion completion,
              int timeoutMs = 50, int attempts = 3);
    bool sendUnacknowledged(Command command, std::uint32_t receiver,
                            std::span<const std::uint8_t> payload);
    bool sendEncodedUnacknowledged(std::span<const std::uint8_t> datagram);

    // Passive round-trip timing. The session keepalive (0x18) and state repeat
    // (0x5A) are sent unacknowledged every 2 s; their send time is stamped and
    // a reply to the same command within 1 s is timed. Nothing extra goes on
    // the wire. -1 until a reply has been seen; whether the radio answers
    // these at all is for the hardware to say.
    [[nodiscard]] int lastRoundTripMs() const noexcept { return m_lastRttMs; }
    [[nodiscard]] qint64 lastRoundTripAgeMs() const noexcept
    {
        return m_rttAge.isValid() ? m_rttAge.elapsed() : -1;
    }
    [[nodiscard]] quint64 roundTripProbes() const noexcept { return m_probesSent; }
    [[nodiscard]] quint64 roundTripReplies() const noexcept { return m_probeReplies; }

private slots:
    void onReadyRead();
    void onTimeout();

private:
    void sendAttempt();
    void armProbe(Command command);
    bool consumeProbeReply(const QByteArray& data);
    void finish(bool success, std::string error = {});

    QUdpSocket* m_socket = nullptr;
    QTimer* m_timer = nullptr;
    QHostAddress m_radio;
    quint16 m_port = kControlPort;
    QByteArray m_datagram;
    Command m_pendingCommand{};
    Completion m_completion;
    int m_timeoutMs = 50;
    int m_attemptLimit = 3;
    int m_attempt = 0;
    // Passive round-trip timing (see lastRoundTripMs()).
    QElapsedTimer m_probeClock;
    Command m_probeCommand{};
    bool m_probeArmed = false;
    int m_lastRttMs = -1;
    QElapsedTimer m_rttAge;
    quint64 m_probesSent = 0;
    quint64 m_probeReplies = 0;
};

} // namespace AetherSDR::sunsdr
