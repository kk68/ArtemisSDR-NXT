// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/DmrHostSession.h"

#include "core/LogManager.h"
#include "core/backends/IRadioBackend.h"
#include "core/dmr/DmrIqReceiver.h"
#include "models/DvCodecLibrary.h"
#include "models/DvIqRecorder.h"
#include "models/DvSpeechPlayer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QTextStream>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

namespace AetherSDR {

// Owned jointly by the session (GUI thread) and the backend's tap (IQ
// thread). `owner` is read and cleared only on the GUI thread, so a report
// posted after stop() finds it null and is dropped.
struct DmrHostSession::Shared : std::enable_shared_from_this<DmrHostSession::Shared> {
    DmrHostSession* owner{nullptr};
    std::unique_ptr<dmr::IqReceiver> receiver;   // IQ thread only
    double rate{0.0};
    std::unique_ptr<DvIqRecorder> recorder;      // IQ thread; ARTEMIS_DV_CAPTURE=1 only

    // ---- Voice (only with a codec plugin) ----------------------------------
    // Decoded on the IQ thread, played from the slice audio path. One slot at
    // a time: the first one to carry voice keeps the speaker until its call ends.
    std::unique_ptr<DvCodecLibrary::Decoder> decoder;   // IQ thread
    int playingSlot{-1};                                 // IQ thread
    DvSpeechPlayer player;
    // What the codec made of the playing call, logged when it ends: real
    // speech decodes with few corrected errors and audible level; noise
    // that slipped past the receiver shows as unusable or silent frames.
    int qFrames{0};
    int qUnusable{0};
    long long qErrors{0};
    double qEnergy{0.0};

    void decodeVoice(int slot, const std::uint8_t* ambe)
    {
        if (!decoder)
            return;
        if (playingSlot < 0)
            playingSlot = slot;
        if (slot != playingSlot)
            return;
        std::array<short, 160> pcm{};
        const int errors = decoder->decode(ambe, pcm.data());
        ++qFrames;
        if (errors < 0)
            ++qUnusable;
        else
            qErrors += errors;
        for (short v : pcm)
            qEnergy += static_cast<double>(v) * v;
        if (errors < 0)
            pcm.fill(0);   // unusable frame: silence
        // Noise is kept out by the receiver (a call needs a clean voice sync
        // and matching EMBs); every frame of an accepted call is played, even
        // from a weak station whose frames need error correction.
        player.push(pcm.data(), pcm.size());
    }

    QString takeVoiceQuality()
    {
        QString q;
        if (qFrames > 0) {
            const int usable = qFrames - qUnusable;
            const double rms = std::sqrt(qEnergy / (160.0 * qFrames));
            q = QStringLiteral("voice %1 frames, %2 unusable, %3 corrected errors per frame, audio %4 dBFS")
                    .arg(qFrames).arg(qUnusable)
                    .arg(usable > 0 ? static_cast<double>(qErrors) / usable : 0.0, 0, 'f', 1)
                    .arg(rms > 0.0 ? 20.0 * std::log10(rms / 32768.0) : -120.0, 0, 'f', 0);
        } else {
            q = decoder ? QStringLiteral("no voice frames reached the codec")
                        : QStringLiteral("no codec");
        }
        const DvSpeechPlayer::Levels lv = player.takeLevels();
        q += QStringLiteral("; played at %1 dBFS (gain x%2) in place of FM audio at %3 dBFS, before AF")
                 .arg(lv.speechDb, 0, 'f', 0).arg(lv.gain, 0, 'f', 1).arg(lv.fmDb, 0, 'f', 0);
        qFrames = qUnusable = 0;
        qErrors = 0;
        qEnergy = 0.0;
        return q;
    }

    void post(std::function<void(DmrHostSession*)> action)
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

QString slotName(int slot) { return slot == 0 ? QStringLiteral("TS1") : QStringLiteral("TS2"); }

} // namespace

DmrHostSession::DmrHostSession(QObject* parent)
    : QObject(parent)
{
}

DmrHostSession::~DmrHostSession()
{
    stop();
}

bool DmrHostSession::start(IRadioBackend* backend, int sliceId, QString* error)
{
    stop();
    if (!backend || !backend->supportsSliceIqTap()) {
        if (error) *error = tr("This radio does not offer receive IQ to the app.");
        return false;
    }
    auto shared = std::make_shared<Shared>();
    shared->owner = this;
    // Signal-triggered IQ capture for offline analysis (ARTEMIS_DV_CAPTURE=1).
    shared->recorder = DvIqRecorder::fromEnvironment("dmr");
    IRadioBackend::SliceIqTap tap =
        [shared](const std::complex<float>* iq, std::size_t count, double rate, double offset) {
        Shared& s = *shared;
        if (!s.receiver || s.rate != rate) {
            s.rate = rate;
            dmr::IqReceiver::Callbacks cb;
            // The receiver lives inside Shared: callbacks hold a raw pointer
            // (no ownership cycle); post() takes a strong reference.
            Shared* raw = &s;
            cb.call = [raw](const dmr::CallEvent& e) {
                DmrCall c;
                c.slot = e.slot;
                c.colorCode = e.colorCode;
                c.hasIds = e.hasLc;
                c.group = e.lc.group();
                c.source = e.lc.src;
                c.destination = e.lc.dst;
                c.encrypted = e.encrypted;
                c.terminated = e.terminated;
                c.voiceBursts = e.voiceBursts;
                const int kind = e.kind == dmr::CallEvent::Kind::Start ? KindStart
                    : e.kind == dmr::CallEvent::Kind::Update ? KindUpdate : KindEnd;
                if (kind == KindEnd && (e.slot == raw->playingSlot || raw->playingSlot < 0)) {
                    const QString quality = raw->takeVoiceQuality();
                    const int slot = e.slot;
                    raw->post([quality, slot](DmrHostSession*) {
                        qCInfo(lcSunSdrRx).noquote()
                            << QStringLiteral("DMR TS%1 call codec check: %2").arg(slot + 1).arg(quality);
                    });
                    raw->playingSlot = -1;
                }
                raw->post([c, kind](DmrHostSession* self) { self->onCallEvent(c, kind); });
            };
            cb.voice = [raw](int slot, const std::uint8_t* ambe) {
                raw->decodeVoice(slot, ambe);
                const QByteArray frame(reinterpret_cast<const char*>(ambe), 9);
                raw->post([slot, frame](DmrHostSession* self) { emit self->voiceFrame(slot, frame); });
            };
            cb.status = [raw](const dmr::ChannelStatus& st) {
                const dmr::RxStats& x = raw->receiver->stats();
                const QString stats = QStringLiteral(
                    "syncs %1, bursts %2, data %3, voice %4, headers %5, terminators %6, "
                    "embedded %7, idle %8, calls %9")
                    .arg(x.syncs).arg(x.bursts).arg(x.dataBursts).arg(x.voiceBursts)
                    .arg(x.headers).arg(x.terminators).arg(x.embeddedLc).arg(x.idle).arg(x.calls);
                raw->post([st, stats](DmrHostSession* self) {
                    qCInfo(lcSunSdrRx).noquote() << "DMR stats:" << stats;
                    self->onStatus(st.locked, st.repeater, st.colorCode, st.inverted);
                });
            };
            s.receiver = std::make_unique<dmr::IqReceiver>(rate, std::move(cb));
        }
        s.receiver->process(iq, count, offset);
        if (s.receiver->status().locked)
            s.player.markDigital();
        if (s.recorder)
            s.recorder->feed(iq, count, rate, offset, s.receiver->channelPowerDb());
    };
    // Voice, if a codec plugin is installed (docs/dv-codec-plugins.md). Looked
    // for again on every start until one is found, so no restart is needed.
    if (!m_codec) {
        QString why;
        m_codec = DvCodecLibrary::load(&why);
        qCInfo(lcSunSdrRx).noquote() << "DMR" << (m_codec ? "codec " + m_codec->path() : why);
    }
    if (m_codec)
        shared->decoder = DvCodecLibrary::open(m_codec, DvCodecLibrary::DmrAmbe2);
    if (shared->decoder)
        m_codecStatus = tr("Voice: %1").arg(m_codec->name());
    else if (m_codec)
        m_codecStatus = tr("Voice: %1 has no DMR decoder, calls and IDs only").arg(m_codec->name());
    else
        m_codecStatus = tr("Voice: no codec plugin installed, calls and IDs only");

    if (!backend->setSliceIqTap(sliceId, std::move(tap))) {
        shared->owner = nullptr;
        if (error) *error = tr("DMR receive runs on slice A. Select slice A and start again.");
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
    m_locked = m_repeater = m_inverted = false;
    m_colorCode = -1;
    m_current[0] = m_current[1] = DmrCall{};
    qCInfo(lcSunSdrRx) << "DMR receive started on slice" << sliceId;
    emit activeChanged(true);
    emit statusChanged();
    return true;
}

void DmrHostSession::stop()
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
        for (int s = 0; s < 2; ++s) {
            if (m_current[s].started.isValid() && !m_current[s].ended) {
                m_current[s].ended = true;
                m_current[s].finished = QDateTime::currentDateTime();
                emit callUpdated(m_current[s]);
            }
            m_current[s] = DmrCall{};
        }
        m_locked = false;
        qCInfo(lcSunSdrRx) << "DMR receive stopped";
        emit activeChanged(false);
        emit statusChanged();
    }
}

void DmrHostSession::onCallEvent(const DmrCall& event, int kind)
{
    const int slot = event.slot & 1;
    DmrCall& c = m_current[slot];
    const QDateTime now = QDateTime::currentDateTime();
    if (kind == KindStart)
        ++m_callsInLock;
    if (kind == KindStart || !c.started.isValid() || c.ended) {
        c = event;
        c.started = now;
        c.ended = false;
    } else {
        const QDateTime started = c.started;
        c = event;
        c.started = started;
    }
    if (kind == KindEnd) {
        c.ended = true;
        c.finished = now;
    }
    const QString who = c.hasIds
        ? QStringLiteral("%1 %2 from %3").arg(c.group ? QStringLiteral("TG") : QStringLiteral("ID"))
              .arg(c.destination).arg(c.source)
        : QStringLiteral("(IDs not yet received)");
    qCInfo(lcSunSdrRx).noquote() << "DMR" << slotName(slot)
        << (kind == KindStart ? "start" : kind == KindUpdate ? "update" : "end")
        << QStringLiteral("CC%1").arg(c.colorCode) << who
        << (kind == KindEnd ? QStringLiteral("%1 ms%2").arg(c.voiceBursts * 60)
                                  .arg(c.terminated ? QString() : QStringLiteral(" (no terminator)"))
                            : QString());
    emit callUpdated(c);
    if (kind == KindEnd)
        c = DmrCall{};
}

void DmrHostSession::onStatus(bool locked, bool repeater, int colorCode, bool inverted)
{
    if (colorCode >= 0 && locked && colorCode != m_colorCode)
        qCInfo(lcSunSdrRx) << "DMR colour code" << colorCode;
    if (locked != m_locked)
        qCInfo(lcSunSdrRx) << "DMR" << (locked ? "locked" : "lost lock")
                           << (repeater ? "(repeater)" : "")
                           << (inverted ? "inverted" : "");
    const QDateTime now = QDateTime::currentDateTime();
    if (locked || m_locked)
        m_lastHeard = now;
    if (locked && !m_locked) {
        m_lockStart = now;
        m_callsInLock = 0;
    } else if (!locked && m_locked && m_lockStart.isValid() && m_callsInLock == 0) {
        emit channelActivity(m_lockStart, now, colorCode >= 0 ? colorCode : m_colorCode, m_repeater);
    }
    m_locked = locked;
    m_repeater = repeater;
    if (colorCode >= 0)
        m_colorCode = colorCode;   // kept after lock is lost: last channel heard
    m_inverted = inverted;
    emit statusChanged();
}

int DmrHostSession::loadIdDirectory(const QString& path, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = tr("Cannot open %1.").arg(path);
        return 0;
    }
    QHash<quint32, QString> ids;
    QTextStream in(&file);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        // RadioID user.csv: RADIO_ID,CALLSIGN,FIRST_NAME,...
        // DMRIds.dat: ID<tab or space>CALLSIGN<...>
        QStringList parts = line.contains(QLatin1Char(','))
            ? line.split(QLatin1Char(','))
            : line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (parts.size() < 2)
            continue;
        bool ok = false;
        const quint32 id = parts[0].trimmed().remove(QLatin1Char('"')).toUInt(&ok);
        if (!ok || id == 0)
            continue;
        const QString call = parts[1].trimmed().remove(QLatin1Char('"')).toUpper();
        if (!call.isEmpty())
            ids.insert(id, call);
    }
    if (ids.isEmpty()) {
        if (error) *error = tr("No radio IDs found in %1.").arg(path);
        return 0;
    }
    m_callsigns = std::move(ids);
    qCInfo(lcSunSdrRx) << "DMR ID directory loaded:" << m_callsigns.size() << "IDs";
    emit statusChanged();
    return static_cast<int>(m_callsigns.size());
}

} // namespace AetherSDR
