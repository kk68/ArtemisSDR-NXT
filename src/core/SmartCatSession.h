#pragma once

#include "SmartCatProtocol.h"

#include <QObject>
#include <QIODevice>
#include <QByteArray>

namespace AetherSDR {

class RadioModel;
class SliceModel;

// Per-connection session for the SmartSDR CAT protocol.
//
// Wraps SmartCatProtocol (pure request/response) with the connection's I/O
// (a TCP socket, or a serial port such as one end of a virtual COM pair) and
// AI mode — the async push of FA/MD updates when slice state changes.
//
// The flexExtensions flag selects whether ZZ-prefixed commands are accepted;
// false = plain Kenwood TS-2000 dialect, true = FlexRadio CAT (default).
class SmartCatSession : public QObject {
    Q_OBJECT

public:
    explicit SmartCatSession(QIODevice* device, RadioModel* model,
                             int vfoA = 0, int vfoB = -1,
                             bool flexExtensions = true,
                             QObject* parent = nullptr);
    ~SmartCatSession() override;

signals:
    void sessionEnded(SmartCatSession* session);

private slots:
    void onReadyRead();
    void onDisconnected();
    void onVfoAFrequencyChanged(double mhz);
    void onVfoAModeChanged(const QString& mode);

private:
    void setAI(bool on);
    void send(const QString& data);

    SliceModel* vfoA() const;

    SmartCatProtocol m_protocol;
    QIODevice*       m_device;
    RadioModel*      m_model;
    QByteArray       m_buffer;
    bool             m_aiEnabled{false};
};

} // namespace AetherSDR
