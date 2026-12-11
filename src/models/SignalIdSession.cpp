// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/SignalIdSession.h"

#include "core/LogManager.h"
#include "core/backends/IRadioBackend.h"
#include "models/DvIqRecorder.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QRunnable>
#include <QThreadPool>

#include <cmath>
#include <functional>

namespace AetherSDR {

// Owned jointly by the session (GUI thread), the backend's tap (IQ thread)
// and analysis jobs (thread pool). `owner` is read and cleared only on the
// GUI thread, so a report posted after stop() finds it null and is dropped.
struct SignalIdSession::Shared : std::enable_shared_from_this<SignalIdSession::Shared> {
    SignalIdSession* owner{nullptr};
    std::unique_ptr<sigid::Classifier> classifier;   // IQ thread only
    double rate{0.0};
    std::unique_ptr<DvIqRecorder> recorder;          // IQ thread; ARTEMIS_DV_CAPTURE=1 only

    void post(std::function<void(SignalIdSession*)> action)
    {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self = shared_from_this(), action = std::move(action)] {
                if (self->owner)
                    action(self->owner);
            },
            Qt::QueuedConnection);
    }
};

SignalIdSession::SignalIdSession(QObject* parent)
    : QObject(parent)
{
    qRegisterMetaType<AetherSDR::SignalIdResult>();
}

SignalIdSession::~SignalIdSession()
{
    stop();
}

bool SignalIdSession::start(IRadioBackend* backend, int sliceId, QString* error)
{
    stop();
    if (!backend || !backend->supportsSliceIqTap()) {
        if (error) *error = tr("This radio does not offer receive IQ to the app.");
        return false;
    }
    auto shared = std::make_shared<Shared>();
    shared->owner = this;
    // Signal-triggered IQ capture for offline analysis (ARTEMIS_DV_CAPTURE=1).
    shared->recorder = DvIqRecorder::fromEnvironment("sigid");
    IRadioBackend::SliceIqTap tap =
        [shared](const std::complex<float>* iq, std::size_t count, double rate, double offset) {
        Shared& s = *shared;
        if (!s.classifier || s.rate != rate) {
            s.rate = rate;
            sigid::Classifier::Callbacks cb;
            Shared* raw = &s;   // the classifier lives inside Shared
            cb.level = [raw](const sigid::Level& level) {
                raw->post([level](SignalIdSession* self) { self->onLevel(level); });
            };
            cb.burst = [raw](sigid::Burst&& burst) {
                // A transmission is identified by its start time on the stream.
                const qint64 id = static_cast<qint64>(std::llround(burst.startSeconds * 1000.0));
                auto job = std::make_shared<sigid::Burst>(std::move(burst));
                std::weak_ptr<Shared> weak = raw->shared_from_this();
                QThreadPool::globalInstance()->start([job, weak, id] {
                    const sigid::Analysis a = sigid::analyse(*job);
                    if (auto self = weak.lock())
                        self->post([a, id](SignalIdSession* session) { session->onAnalysis(a, id); });
                });
            };
            s.classifier = std::make_unique<sigid::Classifier>(rate, std::move(cb));
        }
        s.classifier->process(iq, count, offset);
        if (s.recorder)
            s.recorder->feed(iq, count, rate, offset, s.classifier->channelPowerDb());
    };

    if (!backend->setSliceIqTap(sliceId, std::move(tap))) {
        shared->owner = nullptr;
        if (error) *error = tr("Signal ID listens on slice A. Select slice A and start again.");
        return false;
    }
    m_backend = backend;
    m_sliceId = sliceId;
    m_shared = std::move(shared);
    m_overDb = 0.0;
    m_floorKnown = m_signal = false;
    m_signalSeconds = 0.0;
    m_startedAt = QDateTime::currentDateTime();
    qCInfo(lcSunSdrRx) << "Signal ID started on slice" << sliceId;
    emit activeChanged(true);
    emit levelChanged();
    return true;
}

void SignalIdSession::stop()
{
    if (m_backend) {
        m_backend->setSliceIqTap(m_sliceId, {});
        m_backend = nullptr;
    }
    if (m_shared) {
        m_shared->owner = nullptr;   // reports already queued are dropped
        m_shared.reset();
    }
    if (m_sliceId >= 0) {
        m_sliceId = -1;
        m_signal = false;
        qCInfo(lcSunSdrRx) << "Signal ID stopped";
        emit activeChanged(false);
        emit levelChanged();
    }
}

void SignalIdSession::onLevel(const sigid::Level& level)
{
    m_floorKnown = level.floorDb > -199.0;
    m_overDb = m_floorKnown ? level.powerDb - level.floorDb : 0.0;
    m_signal = level.signal;
    m_signalSeconds = level.signalSeconds;
    emit levelChanged();
}

void SignalIdSession::onAnalysis(const sigid::Analysis& a, qint64 id)
{
    SignalIdResult r;
    r.kind = a.kind;
    r.confidence = a.confidence;
    r.label = QString::fromStdString(a.label);
    for (const auto& e : a.evidence)
        r.evidence << QString::fromStdString(e);
    for (const auto& p : a.packets)
        r.packets << QString::fromStdString(sigid::describeAx25(p));
    r.heard = m_startedAt.addMSecs(id);
    r.durationSeconds = a.durationSeconds;
    r.peakDb = a.peakDb;
    r.snrDb = a.snrDb;
    r.bandwidthHz = a.bandwidthHz;
    r.ongoing = a.ongoing;
    r.id = id;
    if (!a.ongoing)
        qCInfo(lcSunSdrRx).noquote() << QStringLiteral("Signal ID: %1 (%2%), %3 s, peak %4 dB%5")
            .arg(r.label).arg(r.confidence).arg(r.durationSeconds, 0, 'f', 1).arg(r.peakDb, 0, 'f', 0)
            .arg(r.packets.isEmpty() ? QString() : QStringLiteral(": ") + r.packets.join(QStringLiteral(" | ")));
    emit result(r);
}

} // namespace AetherSDR
