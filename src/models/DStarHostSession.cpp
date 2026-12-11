// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/DStarHostSession.h"

#include "core/backends/IRadioBackend.h"
#include "models/DStarModel.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QMap>
#include <QMetaObject>

#include <functional>

#ifdef AETHER_HAVE_DSTAR_HOST
#include "core/dstar/DStarIqReceiver.h"
#endif

namespace AetherSDR {

// Owned jointly by the session (GUI thread) and the backend's tap (IQ
// thread). `owner` is read and cleared only on the GUI thread, so a report
// posted after stop() finds it null and is dropped.
struct DStarHostSession::Shared : std::enable_shared_from_this<DStarHostSession::Shared> {
    DStarHostSession* owner{nullptr};
    int sliceId{-1};
#ifdef AETHER_HAVE_DSTAR_HOST
    std::unique_ptr<dstar::IqReceiver> receiver;   // IQ thread only
    double rate{0.0};
#endif
};

namespace {

#ifdef AETHER_HAVE_DSTAR_HOST
void postToOwner(const std::shared_ptr<DStarHostSession::Shared>& shared,
                 std::function<void(DStarHostSession*)> action);
#endif

} // namespace

DStarHostSession::DStarHostSession(DStarModel* model, QObject* parent)
    : QObject(parent)
    , m_model(model)
{
}

DStarHostSession::~DStarHostSession()
{
    stop();
}

bool DStarHostSession::compiledIn()
{
#ifdef AETHER_HAVE_DSTAR_HOST
    return true;
#else
    return false;
#endif
}

bool DStarHostSession::start(IRadioBackend* backend, int sliceId, QString* error)
{
    stop();
#ifdef AETHER_HAVE_DSTAR_HOST
    if (!backend || !backend->supportsSliceIqTap()) {
        if (error) *error = tr("This radio does not offer receive IQ to the app.");
        return false;
    }
    auto shared = std::make_shared<Shared>();
    shared->owner = this;
    shared->sliceId = sliceId;

    IRadioBackend::SliceIqTap tap =
        [shared](const std::complex<float>* iq, std::size_t count, double rate, double offset) {
        Shared& s = *shared;
        if (!s.receiver || s.rate != rate) {
            s.rate = rate;
            dstar::IqReceiver::Callbacks cb;
            // The receiver lives inside Shared, so its callbacks hold a raw
            // pointer (no ownership cycle) and take a strong reference only
            // for the post to the GUI thread.
            Shared* raw = &s;
            cb.header = [raw](const dstar::RxHeader& h) {
                const auto shared = raw->shared_from_this();
                QMap<QString, QString> report;
                report.insert(QStringLiteral("slice"), QString::number(shared->sliceId));
                report.insert(QStringLiteral("own_call1_rx"), QString::fromStdString(h.myCall));
                report.insert(QStringLiteral("own_call2_rx"), QString::fromStdString(h.suffix));
                report.insert(QStringLiteral("companion_call_rx"), QString::fromStdString(h.urCall));
                report.insert(QStringLiteral("departure_rptr_rx"), QString::fromStdString(h.rpt1));
                report.insert(QStringLiteral("destination_rptr_rx"), QString::fromStdString(h.rpt2));
                const QString call = QString::fromStdString(h.myCall);
                postToOwner(shared, [report, call](DStarHostSession* self) {
                    self->m_model->handleWaveformStatus(report);
                    self->m_model->setHostReceiveDetail(
                        tr("Last heard %1 at %2").arg(call,
                            QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"))));
                });
            };
            cb.message = [raw](const std::string& text) {
                const auto shared = raw->shared_from_this();
                QMap<QString, QString> report;
                report.insert(QStringLiteral("slice"), QString::number(shared->sliceId));
                report.insert(QStringLiteral("message"), QString::fromStdString(text));
                postToOwner(shared, [report](DStarHostSession* self) {
                    self->m_model->handleWaveformStatus(report);
                });
            };
            cb.voice = [raw](const std::uint8_t* ambe) {
                const auto shared = raw->shared_from_this();
                const QByteArray frame(reinterpret_cast<const char*>(ambe), 9);
                postToOwner(shared, [frame](DStarHostSession* self) {
                    emit self->voiceFrame(self->m_sliceId, frame);
                });
            };
            cb.end = [raw] {
                const auto shared = raw->shared_from_this();
                QMap<QString, QString> report;
                report.insert(QStringLiteral("slice"), QString::number(shared->sliceId));
                report.insert(QStringLiteral("RX"), QStringLiteral("END"));
                postToOwner(shared, [report](DStarHostSession* self) {
                    self->m_model->handleWaveformStatus(report);
                });
            };
            s.receiver = std::make_unique<dstar::IqReceiver>(rate, std::move(cb));
        }
        s.receiver->process(iq, count, offset);
    };
    if (!backend->setSliceIqTap(sliceId, std::move(tap))) {
        shared->owner = nullptr;
        if (error) *error = tr("D-STAR receive runs on slice A. Select slice A and start again.");
        return false;
    }
    m_backend = backend;
    m_sliceId = sliceId;
    m_shared = std::move(shared);
    m_model->setHostReceiveActive(true, sliceId);
    return true;
#else
    Q_UNUSED(backend); Q_UNUSED(sliceId);
    if (error) *error = tr("This build has no D-STAR support.");
    return false;
#endif
}

void DStarHostSession::stop()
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
        m_model->setHostReceiveActive(false);
    }
}

namespace {

#ifdef AETHER_HAVE_DSTAR_HOST
void postToOwner(const std::shared_ptr<DStarHostSession::Shared>& shared,
                 std::function<void(DStarHostSession*)> action)
{
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [shared, action = std::move(action)] {
            if (shared->owner)
                action(shared->owner);
        },
        Qt::QueuedConnection);
}
#endif

} // namespace

} // namespace AetherSDR
