// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Signal identification for host-DSP radios (SunSDR): installs a slice IQ
// tap, watches the channel against its noise floor, and for each
// transmission reports what it most likely is (APRS packet, DMR, Fusion,
// D-STAR-like GMSK, P25-like 4FSK, analog FM with CTCSS, carrier, ...) with
// the evidence. Detection runs on the IQ thread; the analysis of each
// transmission runs on the thread pool; results arrive on the GUI thread.

#include "core/sigid/SignalClassifier.h"

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>

#include <memory>

namespace AetherSDR {

class IRadioBackend;

struct SignalIdResult {
    sigid::Kind kind{sigid::Kind::Unknown};
    int confidence{0};
    QString label;
    QStringList evidence;
    QStringList packets;          // decoded AX.25, "SRC>DEST,PATH: info"
    QDateTime heard;              // when the transmission started
    double durationSeconds{0.0};
    double peakDb{0.0};
    double snrDb{0.0};
    double bandwidthHz{0.0};
    bool ongoing{false};          // more results for this transmission will follow
    qint64 id{0};                 // same for every result of one transmission

    QString kindName() const { return QString::fromLatin1(sigid::kindName(kind)); }
};

class SignalIdSession : public QObject {
    Q_OBJECT

public:
    explicit SignalIdSession(QObject* parent = nullptr);
    ~SignalIdSession() override;

    bool start(IRadioBackend* backend, int sliceId, QString* error = nullptr);
    void stop();
    bool active() const { return m_backend != nullptr; }

    // Latest channel level (GUI thread).
    double levelOverFloorDb() const { return m_overDb; }
    bool floorKnown() const { return m_floorKnown; }
    bool signalOn() const { return m_signal; }
    double signalSeconds() const { return m_signalSeconds; }

    struct Shared;   // shared with the IQ-thread tap; defined in the .cpp

signals:
    void activeChanged(bool active);
    void levelChanged();
    void result(const AetherSDR::SignalIdResult& result);

private:
    friend struct Shared;
    void onLevel(const sigid::Level& level);
    void onAnalysis(const sigid::Analysis& analysis, qint64 id);

    IRadioBackend* m_backend{nullptr};
    int m_sliceId{-1};
    std::shared_ptr<Shared> m_shared;
    double m_overDb{0.0};
    bool m_floorKnown{false};
    bool m_signal{false};
    double m_signalSeconds{0.0};
    QDateTime m_startedAt;        // wall clock at stream time 0
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::SignalIdResult)
