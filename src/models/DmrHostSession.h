// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Runs DMR receive inside the app for host-DSP radios (SunSDR): installs a
// slice IQ tap on the backend, demodulates on the IQ thread, and reports calls
// (slot, colour code, talkgroup, radio ID) and channel lock to the GUI thread.
// Speech needs a codec plugin (docs/dv-codec-plugins.md): with one, decoded
// voice replaces the slice audio during calls.

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QString>

#include <memory>

namespace AetherSDR {

class IRadioBackend;
class DvCodecLibrary;

struct DmrCall {
    int slot{0};             // 0 = TS1, 1 = TS2
    int colorCode{-1};
    bool hasIds{false};
    bool group{true};
    quint32 source{0};
    quint32 destination{0};
    bool encrypted{false};
    bool ended{false};
    bool terminated{false};  // ended with a terminator (not a timeout)
    int voiceBursts{0};      // 60 ms each
    QDateTime started;
    QDateTime finished;
};

class DmrHostSession : public QObject {
    Q_OBJECT

public:
    explicit DmrHostSession(QObject* parent = nullptr);
    ~DmrHostSession() override;

    bool start(IRadioBackend* backend, int sliceId, QString* error = nullptr);
    void stop();
    bool active() const { return m_backend != nullptr; }
    int sliceId() const { return m_sliceId; }

    bool locked() const { return m_locked; }
    bool repeater() const { return m_repeater; }
    int colorCode() const { return m_colorCode; }
    bool inverted() const { return m_inverted; }
    QDateTime lastHeard() const { return m_lastHeard; }   // last time a DMR signal was locked
    // "Voice: <codec>" or why there is no voice (known after the first start).
    QString voiceStatus() const { return m_codecStatus; }

    // Radio ID -> callsign, from a RadioID.net user.csv or a DMRIds.dat file.
    int loadIdDirectory(const QString& path, QString* error = nullptr);
    QString callsignFor(quint32 id) const { return m_callsigns.value(id); }
    int directorySize() const { return static_cast<int>(m_callsigns.size()); }

    struct Shared;   // shared with the IQ-thread tap; defined in the .cpp

signals:
    void activeChanged(bool active);
    void statusChanged();
    // A call started, gained IDs, or ended (call.ended).
    void callUpdated(const AetherSDR::DmrCall& call);
    void voiceFrame(int slot, const QByteArray& ambe9);
    // A locked period with no call in it (a repeater beacon or hang time).
    void channelActivity(const QDateTime& start, const QDateTime& end, int colorCode, bool repeater);

private:
    friend struct Shared;
    void onCallEvent(const DmrCall& event, int kind);
    void onStatus(bool locked, bool repeater, int colorCode, bool inverted);

    IRadioBackend* m_backend{nullptr};
    int m_sliceId{-1};
    std::shared_ptr<Shared> m_shared;
    bool m_locked{false};
    bool m_repeater{false};
    int m_colorCode{-1};
    bool m_inverted{false};
    QDateTime m_lastHeard;
    QDateTime m_lockStart;
    int m_callsInLock{0};
    DmrCall m_current[2];
    QHash<quint32, QString> m_callsigns;
    std::shared_ptr<DvCodecLibrary> m_codec;   // loaded on first start
    QString m_codecStatus;
};

} // namespace AetherSDR
