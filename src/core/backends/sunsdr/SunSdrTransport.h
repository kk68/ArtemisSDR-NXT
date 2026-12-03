#pragma once

#include "SunSdrProtocol.h"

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

private slots:
    void onReadyRead();
    void onTimeout();

private:
    void sendAttempt();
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
};

} // namespace AetherSDR::sunsdr
