// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Runs Yaesu System Fusion (C4FM) receive inside the app for host-DSP radios
// (SunSDR): installs a slice IQ tap on the backend, demodulates on the IQ
// thread, and reports calls (callsigns, repeater, DG-ID, mode) and channel
// lock to the GUI thread. Speech in DN mode needs a codec plugin
// (docs/dv-codec-plugins.md): with one, decoded voice replaces the slice audio.

#include <QDateTime>
#include <QObject>
#include <QString>

#include <memory>

namespace AetherSDR {

class IRadioBackend;
class DvCodecLibrary;

struct YsfCall {
    QString source;          // talker's callsign, empty until heard
    QString destination;
    QString downlink;        // repeater it came from
    QString uplink;          // repeater the talker keyed
    int dataType{2};         // 0 V/D mode 1, 1 data, 2 DN (V/D mode 2), 3 VW (voice FR)
    int dgid{0};
    bool repeater{false};
    bool fromHeader{false};
    bool ended{false};
    bool terminated{false};  // ended with a terminator (not a fade)
    int frames{0};           // 100 ms each
    QDateTime started;
    QDateTime finished;

    QString modeName() const;
};

class YsfHostSession : public QObject {
    Q_OBJECT

public:
    explicit YsfHostSession(QObject* parent = nullptr);
    ~YsfHostSession() override;

    bool start(IRadioBackend* backend, int sliceId, QString* error = nullptr);
    void stop();
    bool active() const { return m_backend != nullptr; }
    int sliceId() const { return m_sliceId; }

    bool locked() const { return m_locked; }
    bool inverted() const { return m_inverted; }
    int dgid() const { return m_dgid; }
    QDateTime lastHeard() const { return m_lastHeard; }
    // "Voice: <codec>" or why there is no voice (known after the first start).
    QString voiceStatus() const { return m_codecStatus; }

    struct Shared;   // shared with the IQ-thread tap; defined in the .cpp

signals:
    void activeChanged(bool active);
    void statusChanged();
    // A call started, gained callsigns, or ended (call.ended).
    void callUpdated(const AetherSDR::YsfCall& call);
    // A locked period with no call in it.
    void channelActivity(const QDateTime& start, const QDateTime& end, int dgid);

private:
    friend struct Shared;
    void onCallEvent(const YsfCall& event, int kind);
    void onStatus(bool locked, bool inverted, int dgid);

    IRadioBackend* m_backend{nullptr};
    int m_sliceId{-1};
    std::shared_ptr<Shared> m_shared;
    bool m_locked{false};
    bool m_inverted{false};
    int m_dgid{-1};
    QDateTime m_lastHeard;
    QDateTime m_lockStart;
    int m_callsInLock{0};
    YsfCall m_current;
    std::shared_ptr<DvCodecLibrary> m_codec;
    QString m_codecStatus;
};

} // namespace AetherSDR
