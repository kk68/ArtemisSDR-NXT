#pragma once

#include "core/Lp500Protocol.h"

#include <QObject>
#include <QString>
#include <QThread>

#include <memory>
#include <optional>

namespace AetherSDR {

class Lp500Worker;

// Read-only USB-HID owner for the TelePost LP-500/LP-700. This class has no
// transmit/PTT API by design: calibration may consume its measurements, but
// only the radio TX session controller may key hardware.
class Lp500Connection final : public QObject {
    Q_OBJECT

public:
    explicit Lp500Connection(QObject* parent = nullptr);
    ~Lp500Connection() override;

    void setEnabled(bool enabled);
    [[nodiscard]] bool isEnabled() const noexcept { return m_enabled; }
    [[nodiscard]] bool isConnected() const noexcept { return m_connected; }
    [[nodiscard]] bool isResponding() const noexcept { return m_responding; }
    [[nodiscard]] QString description() const { return m_description; }
    [[nodiscard]] std::optional<Lp500::Telemetry> latest() const { return m_latest; }

signals:
    void connected(const QString& description);
    void disconnected();
    void respondingChanged(bool responding);
    void telemetryUpdated(const AetherSDR::Lp500::Telemetry& telemetry);
    void connectionError(const QString& message);

private slots:
    void handleConnected(const QString& description);
    void handleDisconnected();
    void handleRespondingChanged(bool responding);
    void handleTelemetry(const AetherSDR::Lp500::Telemetry& telemetry);

private:
    std::unique_ptr<Lp500Worker> m_worker;
    QThread m_workerThread;
    bool m_enabled{false};
    bool m_connected{false};
    bool m_responding{false};
    QString m_description;
    std::optional<Lp500::Telemetry> m_latest;
};

} // namespace AetherSDR
