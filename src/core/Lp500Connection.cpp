#include "core/Lp500Connection.h"

#include "core/LogManager.h"

#ifdef HAVE_HIDAPI
#include <hidapi/hidapi.h>
#endif

#include <QMetaObject>
#include <QTimer>

#include <array>
#include <functional>
#include <string>

namespace AetherSDR {
namespace {
constexpr int kPollIntervalMs = 100;
constexpr int kStaleTicks = 10;
constexpr int kReconnectTicks = 20;

#ifdef HAVE_HIDAPI
QString fromWide(const wchar_t* text)
{
    return text ? QString::fromWCharArray(text) : QString{};
}
#endif
} // namespace

// HIDAPI enumeration/open can block for over 100 ms on Windows when a
// remembered LP-500 is unplugged. Every HID call stays on this worker so the
// two-second reconnect cadence cannot pause the GUI/QRhi render thread.
class Lp500Worker final : public QObject {
public:
    std::function<void(const QString&)> connected;
    std::function<void()> disconnected;
    std::function<void(bool)> respondingChanged;
    std::function<void(const Lp500::Telemetry&)> telemetryUpdated;
    std::function<void(const QString&)> connectionError;

    ~Lp500Worker() override { closeDevice(); }

    void setEnabled(bool enabled)
    {
        if (m_enabled == enabled) {
            return;
        }
        m_enabled = enabled;
        if (!enabled) {
            if (m_timer) {
                m_timer->stop();
            }
            closeDevice();
            return;
        }
        if (!m_timer) {
            m_timer = new QTimer(this);
            m_timer->setInterval(kPollIntervalMs);
            m_timer->setTimerType(Qt::PreciseTimer);
            connect(m_timer, &QTimer::timeout, this, [this]() { service(); });
        }
        m_reconnectTicks = kReconnectTicks;
        m_timer->start();
        service();
    }

private:
    bool openDevice()
    {
#ifndef HAVE_HIDAPI
        connectionError(QStringLiteral("ArtemisSDR-NXT was built without USB HID support"));
        return false;
#else
        if (hid_init() != 0) {
            connectionError(QStringLiteral("Could not initialize USB HID support"));
            return false;
        }
        hid_device* device = hid_open(Lp500::kVendorId, Lp500::kProductId, nullptr);
        if (!device) {
            return false;
        }
        if (hid_set_nonblocking(device, 1) != 0) {
            hid_close(device);
            connectionError(QStringLiteral("LP-500 could not enter nonblocking mode"));
            return false;
        }

        wchar_t product[128]{};
        wchar_t serial[128]{};
        hid_get_product_string(device, product, std::size(product));
        hid_get_serial_number_string(device, serial, std::size(serial));
        const QString productName = fromWide(product).trimmed();
        const QString serialNumber = fromWide(serial).trimmed();
        m_description = productName.isEmpty()
            ? QStringLiteral("TelePost LP-500/700") : productName;
        if (!serialNumber.isEmpty()) {
            m_description += QStringLiteral(" — S/N %1").arg(serialNumber);
        }
        m_device = device;
        m_ticksSinceTelemetry = 0;
        qCInfo(lcDevices) << "LP-500 connected:" << m_description;
        connected(m_description);
        return true;
#endif
    }

    void closeDevice()
    {
#ifdef HAVE_HIDAPI
        if (m_device) {
            hid_close(static_cast<hid_device*>(m_device));
        }
#endif
        const bool wasConnected = m_device != nullptr;
        m_device = nullptr;
        m_description.clear();
        setResponding(false);
        if (wasConnected) {
            qCInfo(lcDevices) << "LP-500 disconnected";
            disconnected();
        }
    }

    void setResponding(bool responding)
    {
        if (m_responding == responding) {
            return;
        }
        m_responding = responding;
        respondingChanged(responding);
    }

    void service()
    {
        if (!m_enabled) {
            return;
        }
        if (!m_device) {
            if (++m_reconnectTicks >= kReconnectTicks) {
                m_reconnectTicks = 0;
                openDevice();
            }
            return;
        }

#ifdef HAVE_HIDAPI
        hid_device* device = static_cast<hid_device*>(m_device);
        const auto request = Lp500::pollReport();
        if (hid_write(device, request.data(), request.size()) < 0) {
            connectionError(QStringLiteral("LP-500 USB write failed: %1")
                                .arg(fromWide(hid_error(device))));
            closeDevice();
            return;
        }

        bool receivedTelemetry = false;
        for (int attempt = 0; attempt < 8; ++attempt) {
            std::array<unsigned char, Lp500::kReportSize> report{};
            const int count = hid_read(device, report.data(), report.size());
            if (count < 0) {
                connectionError(QStringLiteral("LP-500 USB read failed: %1")
                                    .arg(fromWide(hid_error(device))));
                closeDevice();
                return;
            }
            if (count == 0) {
                break;
            }
            if (count != static_cast<int>(Lp500::kReportSize)
                || Lp500::isCommandEcho(report)) {
                continue;
            }
            std::string error;
            const std::optional<Lp500::Telemetry> telemetry =
                Lp500::decodeTelemetry(report, &error);
            if (!telemetry) {
                qCWarning(lcDevices) << "LP-500 ignored invalid report:"
                                     << QString::fromStdString(error);
                continue;
            }
            receivedTelemetry = true;
            telemetryUpdated(*telemetry);
        }

        if (receivedTelemetry) {
            m_ticksSinceTelemetry = 0;
            setResponding(true);
        } else if (++m_ticksSinceTelemetry >= kStaleTicks) {
            setResponding(false);
        }
#endif
    }

    void* m_device{nullptr};
    QTimer* m_timer{nullptr};
    bool m_enabled{false};
    bool m_responding{false};
    int m_ticksSinceTelemetry{0};
    int m_reconnectTicks{0};
    QString m_description;
};

Lp500Connection::Lp500Connection(QObject* parent)
    : QObject(parent), m_worker(std::make_unique<Lp500Worker>())
{
    m_workerThread.setObjectName(QStringLiteral("lp500-hid"));
    m_worker->connected = [this](const QString& description) {
        QMetaObject::invokeMethod(this, [this, description]() {
            handleConnected(description);
        }, Qt::QueuedConnection);
    };
    m_worker->disconnected = [this]() {
        QMetaObject::invokeMethod(this, [this]() { handleDisconnected(); },
                                  Qt::QueuedConnection);
    };
    m_worker->respondingChanged = [this](bool responding) {
        QMetaObject::invokeMethod(this, [this, responding]() {
            handleRespondingChanged(responding);
        }, Qt::QueuedConnection);
    };
    m_worker->telemetryUpdated = [this](const Lp500::Telemetry& telemetry) {
        QMetaObject::invokeMethod(this, [this, telemetry]() {
            handleTelemetry(telemetry);
        }, Qt::QueuedConnection);
    };
    m_worker->connectionError = [this](const QString& message) {
        QMetaObject::invokeMethod(this, [this, message]() {
            emit connectionError(message);
        }, Qt::QueuedConnection);
    };
    m_worker->moveToThread(&m_workerThread);
    m_workerThread.start();
}

Lp500Connection::~Lp500Connection()
{
    if (m_workerThread.isRunning()) {
        QMetaObject::invokeMethod(m_worker.get(), [worker = m_worker.get()]() {
            worker->setEnabled(false);
        }, Qt::BlockingQueuedConnection);
        m_workerThread.quit();
        m_workerThread.wait();
    }
    m_worker.reset();
}

void Lp500Connection::setEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    QMetaObject::invokeMethod(m_worker.get(), [worker = m_worker.get(), enabled]() {
        worker->setEnabled(enabled);
    }, Qt::QueuedConnection);
    if (!enabled) {
        handleDisconnected();
    }
}

void Lp500Connection::handleConnected(const QString& description)
{
    m_connected = true;
    m_description = description;
    m_latest.reset();
    emit connected(description);
}

void Lp500Connection::handleDisconnected()
{
    const bool wasConnected = m_connected;
    m_connected = false;
    m_responding = false;
    m_description.clear();
    m_latest.reset();
    if (wasConnected) {
        emit disconnected();
    }
}

void Lp500Connection::handleRespondingChanged(bool responding)
{
    if (m_responding == responding) {
        return;
    }
    m_responding = responding;
    emit respondingChanged(responding);
}

void Lp500Connection::handleTelemetry(const Lp500::Telemetry& telemetry)
{
    m_latest = telemetry;
    emit telemetryUpdated(telemetry);
}

} // namespace AetherSDR
