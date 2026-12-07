#pragma once

#include <QObject>
#include <QList>
#include <QString>

class QIODevice;
class QTcpServer;
class QTcpSocket;
class QSocketNotifier;

namespace AetherSDR {

class RadioModel;
class RigctlProtocol;
class SmartCatProtocol;
class SmartCatSession;

enum class CatDialect {
    Rigctld,   // Hamlib rigctld protocol (newline-framed)
    TS2000,    // Kenwood TS-2000 CAT, no Flex ZZ extensions
    FlexCAT    // Kenwood TS-2000 + FlexRadio ZZ extensions
};

// Whether a dialect has a configurable VFO B. rigctld (Hamlib) is single-VFO per
// port — RigctlProtocol has no VFO B input; split is create-on-demand. The
// SmartSDR dialects (TS-2000 / FlexCAT) support a configured VFO B (dual-VFO).
// Single definition so the config UI — and any future config surface — agrees.
inline bool dialectSupportsVfoB(CatDialect d) { return d != CatDialect::Rigctld; }

// Unified CAT port: one TCP server + one PTY (non-Windows), any dialect.
// Replaces the separate RigctlServer / SmartCatServer / RigctlPty hierarchy.
//
// It can also serve a serial port, in the same dialect, alongside the TCP
// server. That is how a program that only talks to a COM port (Winlink
// Express, N1MM, older loggers) reaches it on Windows, where there is no PTY:
// it opens one end of a virtual COM pair (com0com, VSPE) and this port the
// other.
//
// Dialect and VFO assignments must be set before calling start().
// They cannot be changed while the port is running (per SmartSDR for Mac UX).
class CatPort : public QObject {
    Q_OBJECT

public:
    static constexpr int kVfoNone = -1;  // VFO B = simplex

    explicit CatPort(RadioModel* model, QObject* parent = nullptr);
    ~CatPort() override;

    bool start(quint16 port);
    void stop();

    bool    isRunning() const;
    quint16 port() const;
    int     clientCount() const;
    QString ptyPath() const;  // empty on Windows or if PTY not running

    // Config (effective only when stopped)
    void       setDialect(CatDialect d) { m_dialect = d; }
    CatDialect dialect() const          { return m_dialect; }
    void       setVfoA(int idx)         { m_vfoA = idx; }
    void       setVfoB(int idx)         { m_vfoB = idx; }
    int        vfoA() const             { return m_vfoA; }
    int        vfoB() const             { return m_vfoB; }
    // Serial port to serve as well ("COM1"), empty for none.
    void       setSerialPort(const QString& name) { m_serialName = name; }
    QString    serialPort() const       { return m_serialName; }
    void       setSerialBaud(int baud)  { m_serialBaud = baud; }
    int        serialBaud() const       { return m_serialBaud; }

    // Whether the serial port is open, and why not when it could not be.
    bool       serialOpen() const       { return m_serialDevice != nullptr; }
    QString    serialError() const      { return m_serialError; }

    // Per-user symlink path for the PTY slave device (GHSA-qxhr-cwrc-pvrm).
    // Mirrors RigctlPty::defaultSymlinkPath() — same platform/path logic.
    static QString defaultSymlinkPath(int portIndex);
    void    setSymlinkPath(const QString& path) { m_symlinkPath = path; }
    QString symlinkPath() const                 { return m_symlinkPath; }

signals:
    void clientCountChanged(int count);
    void ptyPathChanged(const QString& path);
    void serialStatusChanged();

private slots:
    void onNewConnection();
    // Rigctld TCP I/O
    void onRigctlData();
    void onRigctlDisconnected();
    // SmartCAT TCP
    void onCatSessionEnded(SmartCatSession* session);
    // PTY data
    void onPtyData();

private:
    void startPty();
    void stopPty();
    void startSerial();
    // One client on a connected TCP socket or the open serial port.
    void attachClient(QIODevice* device);

    // Rigctld client state (inline, mirrors former RigctlServer)
    struct RigctlClient {
        QIODevice*      socket{nullptr};  // a TCP socket or the serial port
        RigctlProtocol* protocol{nullptr};
        QByteArray      buffer;
    };

    RadioModel*             m_model;
    CatDialect              m_dialect{CatDialect::Rigctld};
    int                     m_vfoA{0};
    int                     m_vfoB{kVfoNone};
    QString                 m_symlinkPath;
    QString                 m_serialName;
    int                     m_serialBaud{115200};
    QIODevice*              m_serialDevice{nullptr};  // owned by its client
    QString                 m_serialError;

    QTcpServer*             m_tcpServer{nullptr};
    QList<RigctlClient>     m_rigctlClients;
    QList<SmartCatSession*> m_catSessions;

    // PTY (non-Windows only)
#ifndef Q_OS_WIN
    int              m_ptyMasterFd{-1};
    int              m_ptySlaveFd{-1};
    QString          m_ptySlavePath;
    QSocketNotifier* m_ptyNotifier{nullptr};
    QByteArray       m_ptyBuffer;
    // Protocol handler for PTY (one of these is active, the other null)
    RigctlProtocol*  m_ptyRigctlProtocol{nullptr};
    SmartCatProtocol* m_ptyCatProtocol{nullptr};
#endif
};

} // namespace AetherSDR
