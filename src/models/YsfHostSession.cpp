// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/YsfHostSession.h"

#include "core/LogManager.h"
#include "core/backends/IRadioBackend.h"
#include "core/ysf/YsfIqReceiver.h"
#include "models/DvCodecLibrary.h"
#include "models/DvIqRecorder.h"
#include "models/DvSpeechPlayer.h"

#include <QCoreApplication>
#include <QDir>
#include <QMetaObject>

#include <cstdio>
#include <functional>
#include <string>

namespace AetherSDR {

QString YsfCall::modeName() const
{
    switch (dataType) {
    case 0: return QStringLiteral("V/D 1");
    case 1: return QStringLiteral("Data");
    case 2: return QStringLiteral("DN");
    default: return QStringLiteral("VW");
    }
}

// Owned jointly by the session (GUI thread) and the backend's tap (IQ
// thread). `owner` is read and cleared only on the GUI thread, so a report
// posted after stop() finds it null and is dropped.
struct YsfHostSession::Shared : std::enable_shared_from_this<YsfHostSession::Shared> {
    YsfHostSession* owner{nullptr};
    std::unique_ptr<ysf::IqReceiver> receiver;   // IQ thread only
    double rate{0.0};
    std::unique_ptr<DvIqRecorder> recorder;      // IQ thread; ARTEMIS_DV_CAPTURE=1 only

    std::unique_ptr<DvCodecLibrary::Decoder> decoder;   // IQ thread
    DvSpeechPlayer player;

    void post(std::function<void(YsfHostSession*)> action)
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

namespace {

enum EventKind { KindStart = 0, KindUpdate = 1, KindEnd = 2 };

YsfCall toCall(const ysf::CallEvent& e)
{
    YsfCall c;
    c.source = QString::fromStdString(e.info.source);
    c.destination = QString::fromStdString(e.info.destination);
    c.downlink = QString::fromStdString(e.info.downlink);
    c.uplink = QString::fromStdString(e.info.uplink);
    c.dataType = e.info.dataType;
    c.dgid = e.info.dgid;
    c.repeater = e.info.repeater;
    c.fromHeader = e.fromHeader;
    c.terminated = e.terminated;
    c.frames = e.frames;
    return c;
}

} // namespace

YsfHostSession::YsfHostSession(QObject* parent)
    : QObject(parent)
{
}

YsfHostSession::~YsfHostSession()
{
    stop();
}

bool YsfHostSession::start(IRadioBackend* backend, int sliceId, QString* error)
{
    stop();
    if (!backend || !backend->supportsSliceIqTap()) {
        if (error) *error = tr("This radio does not offer receive IQ to the app.");
        return false;
    }
    auto shared = std::make_shared<Shared>();
    shared->owner = this;
    // Signal-triggered IQ capture for offline analysis (ARTEMIS_DV_CAPTURE=1).
    shared->recorder = DvIqRecorder::fromEnvironment("ysf");
    IRadioBackend::SliceIqTap tap =
        [shared](const std::complex<float>* iq, std::size_t count, double rate, double offset) {
        Shared& s = *shared;
        if (!s.receiver || s.rate != rate) {
            s.rate = rate;
            ysf::IqReceiver::Callbacks cb;
            Shared* raw = &s;   // the receiver lives inside Shared
            cb.call = [raw](const ysf::CallEvent& e) {
                const YsfCall c = toCall(e);
                const int kind = e.kind == ysf::CallEvent::Kind::Start ? KindStart
                    : e.kind == ysf::CallEvent::Kind::Update ? KindUpdate : KindEnd;
                raw->post([c, kind](YsfHostSession* self) { self->onCallEvent(c, kind); });
            };
            cb.voice = [raw](const std::uint8_t* ambe49) {
                if (!raw->decoder)
                    return;
                short pcm[160];
                raw->decoder->decode(ambe49, pcm);
                raw->player.push(pcm, 160);
            };
            cb.status = [raw](const ysf::ChannelStatus& st) {
                const ysf::RxStats& x = raw->receiver->stats();
                const QString stats = QStringLiteral(
                    "syncs %1, frames %2, fich %3 good %4 bad, headers %5, terminators %6, "
                    "voice %7, data %8, calls %9")
                    .arg(x.syncs).arg(x.frames).arg(x.fichOk).arg(x.fichBad).arg(x.headers)
                    .arg(x.terminators).arg(x.voiceFrames).arg(x.dataChannels).arg(x.calls);
                raw->post([st, stats](YsfHostSession* self) {
                    qCInfo(lcSunSdrRx).noquote() << "YSF stats:" << stats;
                    self->onStatus(st.locked, st.inverted, st.dgid);
                });
            };
            s.receiver = std::make_unique<ysf::IqReceiver>(rate, std::move(cb));
        }
        s.receiver->process(iq, count, offset);
        if (s.receiver->status().locked)
            s.player.markDigital();
        if (s.recorder)
            s.recorder->feed(iq, count, rate, offset, s.receiver->channelPowerDb());
    };

    // Voice, if a codec plugin with the AMBE+2 parameter mode is installed.
    if (!m_codec) {
        QString why;
        m_codec = DvCodecLibrary::load(&why);
        qCInfo(lcSunSdrRx).noquote() << "YSF" << (m_codec ? "codec " + m_codec->path() : why);
    }
    if (m_codec)
        shared->decoder = DvCodecLibrary::open(m_codec, DvCodecLibrary::Ambe2Params);
    if (shared->decoder)
        m_codecStatus = tr("Voice: %1 (DN mode)").arg(m_codec->name());
    else if (m_codec)
        m_codecStatus = tr("Voice: %1 has no Fusion (AMBE+2 parameter) decoder, callsigns only")
                            .arg(m_codec->name());
    else
        m_codecStatus = tr("Voice: no codec plugin installed, callsigns only");

    if (!backend->setSliceIqTap(sliceId, std::move(tap))) {
        shared->owner = nullptr;
        if (error) *error = tr("Fusion receive runs on slice A. Select slice A and start again.");
        return false;
    }
    // Always: decoded speech during calls when a codec is installed, and
    // silence otherwise: the raw digital audio is never played.
    backend->setSliceAudioSubstitute(sliceId,
        [shared](float* stereo, std::size_t frames, double rate) {
            return shared->player.substitute(stereo, frames, rate);
        });
    m_backend = backend;
    m_sliceId = sliceId;
    m_shared = std::move(shared);
    m_locked = m_inverted = false;
    m_dgid = -1;
    m_current = YsfCall{};
    qCInfo(lcSunSdrRx) << "YSF receive started on slice" << sliceId;
    emit activeChanged(true);
    emit statusChanged();
    return true;
}

void YsfHostSession::stop()
{
    if (m_backend) {
        m_backend->setSliceIqTap(m_sliceId, {});
        m_backend->setSliceAudioSubstitute(m_sliceId, {});
        m_backend = nullptr;
    }
    if (m_shared) {
        m_shared->owner = nullptr;   // reports already queued are dropped
        m_shared.reset();
    }
    if (m_sliceId >= 0) {
        m_sliceId = -1;
        if (m_current.started.isValid() && !m_current.ended) {
            m_current.ended = true;
            m_current.finished = QDateTime::currentDateTime();
            emit callUpdated(m_current);
        }
        m_current = YsfCall{};
        m_locked = false;
        qCInfo(lcSunSdrRx) << "YSF receive stopped";
        emit activeChanged(false);
        emit statusChanged();
    }
}

void YsfHostSession::onCallEvent(const YsfCall& event, int kind)
{
    YsfCall& c = m_current;
    const QDateTime now = QDateTime::currentDateTime();
    if (kind == KindStart)
        ++m_callsInLock;
    if (kind == KindStart || !c.started.isValid() || c.ended) {
        c = event;
        c.started = now;
        c.ended = false;
    } else {
        const QDateTime started = c.started;
        const bool fromHeader = c.fromHeader;
        c = event;
        c.started = started;
        c.fromHeader = fromHeader;
    }
    if (kind == KindEnd) {
        c.ended = true;
        c.finished = now;
    }
    QString who = c.source.isEmpty() ? QStringLiteral("(callsign not yet received)")
                                     : QStringLiteral("from %1").arg(c.source);
    if (!c.destination.isEmpty())
        who += QStringLiteral(" to %1").arg(c.destination);
    if (!c.downlink.isEmpty() || !c.uplink.isEmpty())
        who += QStringLiteral(" via %1/%2").arg(c.uplink, c.downlink);
    qCInfo(lcSunSdrRx).noquote() << "YSF"
        << (kind == KindStart ? "start" : kind == KindUpdate ? "update" : "end")
        << c.modeName() << QStringLiteral("DG-ID %1").arg(c.dgid) << who
        << (kind == KindEnd ? QStringLiteral("%1 ms%2").arg(c.frames * 100)
                                  .arg(c.terminated ? QString() : QStringLiteral(" (no terminator)"))
                            : QString());
    emit callUpdated(c);
    if (kind == KindEnd)
        c = YsfCall{};
}

void YsfHostSession::onStatus(bool locked, bool inverted, int dgid)
{
    if (locked != m_locked)
        qCInfo(lcSunSdrRx) << "YSF" << (locked ? "locked" : "lost lock") << (inverted ? "inverted" : "");
    const QDateTime now = QDateTime::currentDateTime();
    if (locked || m_locked)
        m_lastHeard = now;
    if (locked && !m_locked) {
        m_lockStart = now;
        m_callsInLock = 0;
    } else if (!locked && m_locked && m_lockStart.isValid() && m_callsInLock == 0) {
        emit channelActivity(m_lockStart, now, dgid >= 0 ? dgid : m_dgid);
    }
    m_locked = locked;
    m_inverted = inverted;
    if (dgid >= 0)
        m_dgid = dgid;
    emit statusChanged();
}

} // namespace AetherSDR
