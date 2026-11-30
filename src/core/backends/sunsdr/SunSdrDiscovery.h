#pragma once

#include "core/RadioDiscovery.h"

#include <QHash>
#include <QObject>

class QTimer;
class QUdpSocket;

namespace AetherSDR::sunsdr {

class SunSdrDiscovery final : public QObject {
    Q_OBJECT
public:
    explicit SunSdrDiscovery(QObject* parent = nullptr);
    ~SunSdrDiscovery() override;

    void start(int intervalMs = 3000);
    void stop();
    void sweepNow();
    [[nodiscard]] bool isRunning() const noexcept;

signals:
    void radioDiscovered(const RadioInfo& info);
    void radioUpdated(const RadioInfo& info);
    void radioLost(const QString& serial);

private slots:
    void onReadyRead();
    void onSweepTimer();

private:
    struct Seen { RadioInfo info; int missedSweeps = 0; };
    QUdpSocket* m_socket = nullptr;
    QTimer* m_timer = nullptr;
    QHash<QString, Seen> m_seen;
};

} // namespace AetherSDR::sunsdr

