#include "core/vst/VstChain.h"

#include "core/vst/VstPaths.h"
#include "core/vst/VstPluginScanner.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QMetaObject>
#include <QStandardPaths>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

Q_LOGGING_CATEGORY(lcVst, "aether.vst", QtWarningMsg)

namespace AetherSDR::vst {

namespace {

constexpr double kSlowBlockMs       = 5.0;
constexpr qint64 kSlowLogPeriodNs   = 200000000;   // one slow-block line per 200 ms
constexpr int    kOldSnapshotWaitMs = 250;         // bounded wait for the audio thread
// Artemis: a consumer behind a deep ring can afford to wait for a late
// bridged reply instead of splicing dry chunks into the wet stream. That is
// the TX chain (deep host ring) and every X86 entry in any scope (the async
// stage's ring). In-process plug-ins ignore the setting.
constexpr int    kDeepRingProcessGraceMs = 30;
constexpr float  kClampAbs          = 8.0f;
// The aligned-dry timeline treats a longer gap between processBlock calls
// as a dead stream: the next feed starts on silence, never on audio from
// before a TX bypass or a master toggle. Matches VstAsyncStage's own fresh-
// feed rule.
constexpr qint64 kDryAlignStaleNs   = 500000000;

// Exactly Artemis' Sanitize(): non-finite -> 0, then clamp to +-8 so a
// misbehaving plug-in cannot push full-scale garbage downstream.
inline float sanitize(float value) noexcept
{
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::clamp(value, -kClampAbs, kClampAbs);
}

inline float mixDryWet(float dry, float wet, float mix) noexcept
{
    wet = sanitize(wet);
    dry = sanitize(dry);
    if (mix <= 0.0f) {
        return dry;
    }
    if (mix >= 1.0f) {
        return wet;
    }
    return sanitize(dry * (1.0f - mix) + wet * mix);
}

qint64 nowNs() noexcept
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

QString displayName(const PluginInfo& info)
{
    if (!info.name.isEmpty()) {
        return info.name;
    }
    const QString stem = QFileInfo(info.path).completeBaseName();
    return stem.isEmpty() ? QStringLiteral("plugin") : stem;
}

} // namespace

VstChain::VstChain(QString scope, RuntimeFactory factory, QObject* parent)
    : QObject(parent)
    , m_scope(std::move(scope))
    , m_factory(std::move(factory))
    , m_bufA(static_cast<size_t>(kMaxBlock) * kChannels, 0.0f)
    , m_bufB(static_cast<size_t>(kMaxBlock) * kChannels, 0.0f)
    , m_workerBufA(static_cast<size_t>(kMaxBlock) * kChannels, 0.0f)
    , m_workerBufB(static_cast<size_t>(kMaxBlock) * kChannels, 0.0f)
{
    m_drySync.ring.assign(static_cast<size_t>(kDryAlignCapFrames) * kChannels, 0.0f);
    m_dryAsync.ring.assign(static_cast<size_t>(kDryAlignCapFrames) * kChannels, 0.0f);
    m_snapshot.store(std::make_shared<const Snapshot>());
    m_loader = std::jthread([this](std::stop_token stop) { loadWorker(stop); });
}

VstChain::~VstChain()
{
    // Stop the loader before anything it could touch goes away. A result it
    // already posted is dropped with this QObject's event queue; the
    // runtime captured in that call is destroyed here, on the GUI thread.
    m_loader.request_stop();
    if (m_loader.joinable()) {
        m_loader.join();
    }
    // Stop the async worker before the snapshot it processes is torn down.
    m_async.reset();
    // Unlink the audio thread first, then unload with a state save.
    std::vector<Slot> retiring = std::move(m_slots);   // not `slots`: that is a Qt keyword macro
    m_slots.clear();
    publishSnapshot();
    for (Slot& slot : retiring) {
        retireRuntime(std::move(slot.runtime), statePathFor(slot.info));
    }
}

// ---------------------------------------------------------------------
// Audio thread
// ---------------------------------------------------------------------

void VstChain::prepare(double sampleRate)
{
    if (!(sampleRate > 0.0)) {
        return;
    }
    const double previous = m_sampleRate.exchange(sampleRate);
    const bool changed = previous != sampleRate;
    // AutoConnection: direct when called on the chain's own thread (tests,
    // GUI-driven stream starts), queued from the audio thread.
    QMetaObject::invokeMethod(this, [this, changed] { reloadAll(changed); }, Qt::AutoConnection);
}

void VstChain::process(float* interleaved, int frames, int channels) noexcept
{
    if (interleaved == nullptr || frames <= 0 || channels != kChannels) {
        return;
    }
    if (!m_enabled.load(std::memory_order_relaxed) || m_bypassed.load(std::memory_order_relaxed)) {
        return;
    }
    // One load per call; the shared_ptr keeps every runtime in the snapshot
    // alive for the whole call even if the GUI thread swaps meanwhile.
    const std::shared_ptr<const Snapshot> snapshot = m_snapshot.load(std::memory_order_acquire);
    if (!snapshot || snapshot->stages.empty()) {
        return;
    }
    if (snapshot->async) {
        // Out-of-process entry in the path: only move samples here. The
        // stage exists (created before this snapshot was published) and
        // outlives every snapshot that names it. Slices stay <= kMaxBlock
        // (< kPrimeFrames) so a block never outruns the primed reserve.
        for (int offset = 0; offset < frames;) {
            const int n = std::min(kMaxBlock, frames - offset);
            m_async->process(interleaved + static_cast<size_t>(offset) * kChannels, n);
            offset += n;
        }
        return;
    }
    float wet = m_wetMix.load(std::memory_order_relaxed);
    wet = std::isfinite(wet) ? std::clamp(wet, 0.0f, 1.0f) : 1.0f;

    for (int offset = 0; offset < frames;) {
        const int n = std::min(kMaxBlock, frames - offset);
        processBlock(*snapshot, interleaved + static_cast<size_t>(offset) * kChannels, n, wet,
                     m_bufA.data(), m_bufB.data());
        offset += n;
    }
}

void VstChain::asyncChunk(float* chunk, int frames) noexcept
{
    // Worker thread of m_async: the chain's ordinary synchronous pass over
    // the current snapshot, on the worker's own scratch pair. Same one-load
    // rule as process(); a snapshot that turned synchronous meanwhile is
    // still valid to run (the stage simply stops being fed afterwards).
    const std::shared_ptr<const Snapshot> snapshot = m_snapshot.load(std::memory_order_acquire);
    if (!snapshot || snapshot->stages.empty() || frames <= 0 || frames > kMaxBlock) {
        return;   // dry chunk
    }
    float wet = m_wetMix.load(std::memory_order_relaxed);
    wet = std::isfinite(wet) ? std::clamp(wet, 0.0f, 1.0f) : 1.0f;
    processBlock(*snapshot, chunk, frames, wet, m_workerBufA.data(), m_workerBufB.data());
}

void VstChain::processBlock(const Snapshot& snapshot, float* block, int frames, float wetMix,
                            float* bufA, float* bufB) noexcept
{
    using clock = std::chrono::steady_clock;
    const int samples = frames * kChannels;
    float* cur   = bufA;
    float* other = bufB;
    std::copy_n(block, samples, cur);

    bool anyProcessed = false;
    int  pathLatency  = 0;   // frames: summed reported latency of the stages that produced `cur`
    for (const Stage& stage : snapshot.stages) {
        Live& live = *stage.live;
        if (live.fault.load(std::memory_order_relaxed)) {
            continue;
        }
        const clock::time_point t0 = clock::now();
        const bool ok = stage.runtime->process(cur, other, frames);
        const double ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        live.lastBlockMs.store(ms, std::memory_order_relaxed);
        if (ms > kSlowBlockMs) {
            const qint64 now  = nowNs();
            const qint64 last = m_lastSlowLogNs.load(std::memory_order_relaxed);
            if (now - last > kSlowLogPeriodNs) {
                m_lastSlowLogNs.store(now, std::memory_order_relaxed);
                qCWarning(lcVst) << "slow block:" << m_scope << live.name
                                 << "ms=" << ms << "frames=" << frames;
            }
        }
        if (!ok) {
            // Entry-local fail-open: this plug-in drops out; the rest of the
            // chain continues on `cur`. The queued call is the one
            // allocation this path can make, and only on the transition.
            if (!live.fault.exchange(true, std::memory_order_acq_rel)) {
                const quint64 id = live.id;
                QMetaObject::invokeMethod(this, [this, id] { onProcessFault(id); }, Qt::QueuedConnection);
            }
            continue;
        }
        std::swap(cur, other);
        anyProcessed = true;
        pathLatency += live.latency.load(std::memory_order_relaxed);
    }

    if (!anyProcessed) {
        return;   // leave the block dry
    }

    // Latency-aligned wet mix. A plug-in that reports latency L emits the
    // audio for source frame T at buffer position T+L, so the dry copy
    // summed below 100% Wet must be the input L frames earlier — otherwise
    // the raw signal arrives ahead of its own processed version and the
    // operator hears two voices instead of a blend (ANAN bench 2026-11-16,
    // Wet at 85%). Cursors count frames fed through this hosting context,
    // not wall clock, so the blend survives the async stage's drop-oldest
    // cuts; a gap of more than half a second (TX bypass, master off)
    // restarts the timeline on silence instead of mixing stale audio.
    DryDelay& delay = snapshot.async ? m_dryAsync : m_drySync;
    const qint64 now = nowNs();
    if (delay.lastCallNs != 0 && now - delay.lastCallNs > kDryAlignStaleNs) {
        resetDryDelay(delay);
    }
    delay.lastCallNs = now;
    const int lat = std::clamp(pathLatency, 0, kDryAlignMaxLatencyFrames);
    const bool blend = wetMix > 0.0f;   // 0% Wet stays transparent, but keeps feeding history

    for (int f = 0; f < frames; ++f) {
        float* s = block + static_cast<size_t>(f) * kChannels;
        float dl = s[0];
        float dr = s[1];
        if (lat > 0) {
            const qint64 src = delay.writeFrame + f - lat;
            if (src >= 0) {
                const size_t idx = static_cast<size_t>(src % kDryAlignCapFrames) * kChannels;
                dl = delay.ring[idx];
                dr = delay.ring[idx + 1];
            } else {
                dl = 0.0f;
                dr = 0.0f;
            }
        }
        const size_t dst =
            static_cast<size_t>((delay.writeFrame + f) % kDryAlignCapFrames) * kChannels;
        delay.ring[dst]     = s[0];
        delay.ring[dst + 1] = s[1];
        if (blend) {
            const float* w = cur + static_cast<size_t>(f) * kChannels;
            s[0] = mixDryWet(dl, w[0], wetMix);
            s[1] = mixDryWet(dr, w[1], wetMix);
        }
    }
    delay.writeFrame += frames;
}

void VstChain::resetDryDelay(DryDelay& delay) noexcept
{
    std::fill(delay.ring.begin(), delay.ring.end(), 0.0f);
    delay.writeFrame = 0;
}

void VstChain::reset() noexcept
{
    // The bridge exposes no per-instance reset; plug-ins flush their own
    // tails. Nothing here touches shared state, by design.
}

// ---------------------------------------------------------------------
// Masters
// ---------------------------------------------------------------------

void VstChain::setEnabled(bool enabled)
{
    if (m_enabled.exchange(enabled) != enabled) {
        if (m_async) {
            m_async->reprime();   // Artemis: a master toggle restarts the timelines
        }
        emit mastersChanged();
    }
}

void VstChain::setBypassed(bool bypassed)
{
    if (m_bypassed.exchange(bypassed) != bypassed) {
        if (m_async) {
            m_async->reprime();
        }
        emit mastersChanged();
    }
}

void VstChain::setWetMix(float mix)
{
    const float clamped = std::isfinite(mix) ? std::clamp(mix, 0.0f, 1.0f) : 1.0f;
    if (m_wetMix.exchange(clamped) != clamped) {
        emit mastersChanged();
    }
}

// ---------------------------------------------------------------------
// Topology (chain thread)
// ---------------------------------------------------------------------

int VstChain::indexOf(quint64 id) const
{
    const auto it = std::ranges::find(m_slots, id, &Slot::id);
    return it == m_slots.end() ? -1 : static_cast<int>(it - m_slots.begin());
}

EntryStatus VstChain::statusOf(const Slot& slot) const
{
    if (!slot.enabled) {
        return EntryStatus::Off;
    }
    if (!slot.fault.isEmpty()) {
        return EntryStatus::Fault;
    }
    if (slot.runtime) {
        return slot.bypassed ? EntryStatus::Bypassed : EntryStatus::Ready;
    }
    if (slot.loading) {
        return EntryStatus::Loading;
    }
    return slot.bypassed ? EntryStatus::Bypassed : EntryStatus::Off;
}

QList<VstChain::Entry> VstChain::entries() const
{
    QList<Entry> out;
    out.reserve(static_cast<qsizetype>(m_slots.size()));
    for (const Slot& slot : m_slots) {
        Entry e;
        e.path     = slot.info.path;
        e.format   = slot.info.format;
        e.name     = displayName(slot.info);
        e.classUid = slot.info.classUid;
        e.enabled  = slot.enabled;
        e.bypassed = slot.bypassed;
        e.status   = statusOf(slot);
        e.fault    = slot.fault;
        if (slot.live) {
            e.latencySamples = slot.live->latency.load(std::memory_order_relaxed);
            e.lastBlockMs    = slot.live->lastBlockMs.load(std::memory_order_relaxed);
        }
        out.append(e);
    }
    return out;
}

int VstChain::addEntry(const PluginInfo& info)
{
    Slot slot;
    slot.id   = m_nextId++;
    slot.info = info;
    if (slot.info.bitness == Bitness::Unknown) {
        // The bitness decides sync vs async hosting; a caller that did not
        // go through the scanner gets it from the PE header here.
        slot.info.bitness = VstPluginScanner::probeBitness(slot.info.path);
    }
    m_slots.push_back(std::move(slot));
    queueLoad(m_slots.back());
    emit entriesChanged();
    return static_cast<int>(m_slots.size()) - 1;
}

void VstChain::removeEntry(int index)
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return;
    }
    Slot removed = std::move(m_slots[static_cast<size_t>(index)]);
    m_slots.erase(m_slots.begin() + index);
    publishSnapshot();   // the audio thread can no longer reach the runtime ...
    retireRuntime(std::move(removed.runtime), statePathFor(removed.info));   // ... so unload it here
    emit entriesChanged();
}

void VstChain::moveEntry(int from, int to)
{
    const int count = static_cast<int>(m_slots.size());
    if (from < 0 || from >= count || to < 0 || to >= count || from == to) {
        return;
    }
    // Pure reorder: the runtimes travel with their slots, nothing reloads.
    if (from < to) {
        std::rotate(m_slots.begin() + from, m_slots.begin() + from + 1, m_slots.begin() + to + 1);
    } else {
        std::rotate(m_slots.begin() + to, m_slots.begin() + from, m_slots.begin() + from + 1);
    }
    publishSnapshot();
    emit entriesChanged();
}

void VstChain::setEntryEnabled(int index, bool enabled)
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return;
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    slot.enabled = enabled;
    if (enabled && !slot.runtime && !slot.loading) {
        slot.fault.clear();   // re-enabling a faulted entry retries the load
        queueLoad(slot);
    }
    publishSnapshot();
    emit entryStatusChanged(index);
}

void VstChain::setEntryBypassed(int index, bool bypassed)
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return;
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    slot.bypassed = bypassed;
    // Bypassed entries are not loaded (see queueLoad); un-bypassing one
    // loads it now.
    if (!bypassed && slot.enabled && !slot.runtime && !slot.loading) {
        slot.fault.clear();
        queueLoad(slot);
    }
    publishSnapshot();
    emit entryStatusChanged(index);
}

bool VstChain::openEditor(int index, void* ownerHandle)
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return false;
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    if (!slot.runtime) {
        // A bypassed entry is not loaded until it is needed: load it now and
        // open the editor when the load lands. Loads never block the GUI.
        if (slot.enabled && slot.fault.isEmpty()) {
            slot.editorPending = true;
            slot.editorOwner = ownerHandle;
            if (!slot.loading) {
                queueLoad(slot, true);
                emit entryStatusChanged(index);
            }
        }
        return false;
    }
    const QString title = QStringLiteral("%1 — ArtemisSDR-NXT VST %2")
                              .arg(displayName(slot.info), m_scope.toUpper());
    return slot.runtime->openEditor(title, ownerHandle);
}

void VstChain::closeEditor(int index)
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return;
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    if (!slot.runtime) {
        return;
    }
    slot.runtime->closeEditor();
    if (!slot.runtime->saveState(statePathFor(slot.info))) {
        qCWarning(lcVst) << m_scope << "state save failed on editor close:" << displayName(slot.info);
    }
}

bool VstChain::isEditorOpen(int index) const
{
    if (index < 0 || index >= static_cast<int>(m_slots.size())) {
        return false;
    }
    const Slot& slot = m_slots[static_cast<size_t>(index)];
    return slot.runtime && slot.runtime->isEditorOpen();
}

int VstChain::latencySamples() const
{
    int total = 0;
    for (const Slot& slot : m_slots) {
        if (slot.enabled && !slot.bypassed && slot.runtime && slot.fault.isEmpty() && slot.live) {
            total += slot.live->latency.load(std::memory_order_relaxed);
        }
    }
    if (isAsync()) {
        total += VstAsyncStage::kPipelineLatencyFrames;
    }
    return total;
}

bool VstChain::isAsync() const noexcept
{
    const std::shared_ptr<const Snapshot> snapshot = m_snapshot.load(std::memory_order_acquire);
    return snapshot && snapshot->async;
}

bool VstChain::isAsyncDryLatched() const
{
    return m_async && m_async->isDryLatched();
}

// ---------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------

QJsonObject VstChain::toJson() const
{
    QJsonArray entries;
    for (const Slot& slot : m_slots) {
        QJsonObject e;
        e[QStringLiteral("path")]     = slot.info.path;
        e[QStringLiteral("format")]   = formatName(slot.info.format);
        if (!slot.info.classUid.isEmpty()) {
            e[QStringLiteral("classUid")] = slot.info.classUid;
        }
        if (!slot.info.name.isEmpty()) {
            e[QStringLiteral("name")] = slot.info.name;   // shown until the load reports
        }
        e[QStringLiteral("enabled")]  = slot.enabled;
        e[QStringLiteral("bypassed")] = slot.bypassed;
        entries.append(e);
    }
    QJsonObject json;
    json[QStringLiteral("version")]  = 1;
    json[QStringLiteral("enabled")]  = isEnabled();
    json[QStringLiteral("bypassed")] = isBypassed();
    json[QStringLiteral("wetMix")]   = static_cast<double>(wetMix());
    json[QStringLiteral("entries")]  = entries;
    return json;
}

void VstChain::fromJson(const QJsonObject& json)
{
    setEnabled(json.value(QStringLiteral("enabled")).toBool(false));
    setBypassed(json.value(QStringLiteral("bypassed")).toBool(false));
    setWetMix(static_cast<float>(json.value(QStringLiteral("wetMix")).toDouble(1.0)));

    // Reconcile like Artemis' SetChain: an entry matching an existing
    // (path, format, classUid) keeps its loaded runtime; the rest are new
    // loads; whatever is left over is unloaded.
    std::vector<Slot> pool = std::move(m_slots);
    m_slots.clear();
    const QJsonArray entries = json.value(QStringLiteral("entries")).toArray();
    for (const QJsonValue& value : entries) {
        const QJsonObject e = value.toObject();
        PluginInfo info;
        info.path     = e.value(QStringLiteral("path")).toString();
        info.format   = parseFormat(e.value(QStringLiteral("format")).toString());
        info.classUid = e.value(QStringLiteral("classUid")).toString().trimmed();
        if (info.path.trimmed().isEmpty()) {
            continue;
        }
        info.name = e.value(QStringLiteral("name")).toString().trimmed();
        if (info.name.isEmpty()) {
            info.name = QFileInfo(info.path).completeBaseName();
        }

        auto match = std::ranges::find_if(pool, [&](const Slot& s) {
            return s.info.format == info.format
                && s.info.path.compare(info.path, Qt::CaseInsensitive) == 0
                && s.info.classUid.compare(info.classUid, Qt::CaseInsensitive) == 0;
        });
        Slot slot;
        if (match != pool.end()) {
            slot = std::move(*match);
            pool.erase(match);
        } else {
            slot.id   = m_nextId++;
            slot.info = info;
            slot.info.bitness = VstPluginScanner::probeBitness(info.path);   // persisted entries carry no bitness
        }
        slot.enabled  = e.value(QStringLiteral("enabled")).toBool(true);
        slot.bypassed = e.value(QStringLiteral("bypassed")).toBool(false);
        m_slots.push_back(std::move(slot));
    }
    for (Slot& slot : m_slots) {
        if (slot.enabled && !slot.runtime && !slot.loading) {
            queueLoad(slot);
        }
    }
    publishSnapshot();
    for (Slot& leftover : pool) {
        retireRuntime(std::move(leftover.runtime), statePathFor(leftover.info));
    }
    emit entriesChanged();
}

QString VstChain::statePathFor(const QString& pluginPath) const
{
    PluginInfo info;
    info.path = pluginPath;
    return statePathFor(info);
}

QString VstChain::statePathFor(const PluginInfo& info) const
{
    const QString root = dataRoot();   // see VstPaths.h: never AppLocalDataLocation
    const QString uid = info.classUid.trimmed().toLower();
    QString stem = uid.isEmpty() ? QFileInfo(info.path).completeBaseName() : info.name;
    for (QChar& c : stem) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('-') && c != QLatin1Char('_')
            && c != QLatin1Char(' ') && c != QLatin1Char('.')) {
            c = QLatin1Char('_');
        }
    }
    stem = stem.trimmed();
    if (stem.isEmpty()) {
        stem = QStringLiteral("plugin");
    }
    QString keyed = info.path.toLower();
    if (!uid.isEmpty()) {
        keyed += QLatin1Char('#') + uid;
    }
    const QByteArray hash = QCryptographicHash::hash(
        keyed.toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
    QString scope = m_scope;
    for (QChar& c : scope) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('-') && c != QLatin1Char('_')) {
            c = QLatin1Char('_');
        }
    }
    return QDir::toNativeSeparators(
        root + QStringLiteral("/vst-state/") + scope + QLatin1Char('/')
        + stem + QLatin1Char('-') + QString::fromLatin1(hash) + QStringLiteral(".vststate"));
}

// ---------------------------------------------------------------------
// Snapshot + runtime lifecycle (chain thread)
// ---------------------------------------------------------------------

void VstChain::publishSnapshot()
{
    auto next = std::make_shared<Snapshot>();
    next->stages.reserve(m_slots.size());
    for (const Slot& slot : m_slots) {
        if (slot.enabled && !slot.bypassed && slot.runtime && slot.fault.isEmpty()
            && slot.live && !slot.live->fault.load(std::memory_order_relaxed)) {
            next->stages.push_back(Stage{slot.runtime, slot.live});
            if (slot.info.bitness == Bitness::X86) {
                next->async = true;
            }
        }
    }
    const bool async = next->async;
    if (async && !m_async) {
        // First out-of-process entry: start the worker before the audio
        // thread can see a snapshot that routes through it. Never torn down
        // until ~VstChain, so a later sync snapshot needs no hand-over.
        m_async = std::make_unique<VstAsyncStage>(
            m_scope, [this](float* chunk, int frames) { asyncChunk(chunk, frames); });
        qCInfo(lcVst) << m_scope << "vst-async stage started (bridged x86 entry in the chain)";
    }
    std::shared_ptr<const Snapshot> old = m_snapshot.exchange(std::move(next), std::memory_order_acq_rel);
    if (async) {
        // Topology change while feeding: re-prime, never empty (Artemis:
        // an emptied wet ring made the next pull latch the whole chain dry).
        m_async->reprime();
    }

    // Hold the old snapshot until the audio thread's in-flight process()
    // has dropped its copy, so its runtimes (and the vector itself) are
    // released here rather than on the audio thread. One audio block is
    // well under the bound; a stalled audio thread parks it in m_retired.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kOldSnapshotWaitMs);
    while (old.use_count() > 1 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (old.use_count() > 1) {
        qCWarning(lcVst) << m_scope << "audio thread still holds an old snapshot; deferring release";
        m_retired.push_back(std::move(old));
    }
    old.reset();
    reapRetired();
}

void VstChain::reapRetired()
{
    std::erase_if(m_retired, [](const std::shared_ptr<const Snapshot>& s) { return s.use_count() <= 1; });
}

void VstChain::retireRuntime(std::shared_ptr<IVstRuntime> runtime, const QString& statePath)
{
    if (!runtime) {
        return;
    }
    if (runtime->isEditorOpen()) {
        runtime->closeEditor();
    }
    if (!runtime->saveState(statePath)) {
        qCWarning(lcVst) << m_scope << "state save failed on unload:" << statePath;
    }
    runtime.reset();   // last owner (publishSnapshot() already unlinked the audio thread)
}

void VstChain::queueLoad(Slot& slot, bool evenIfBypassed)
{
    const int rate = static_cast<int>(m_sampleRate.load(std::memory_order_relaxed));
    if (rate <= 0 || !slot.enabled || slot.loading) {
        return;   // prepare() will pick it up once the rate is known
    }
    // A bypassed plug-in is not loaded until it is un-bypassed or its editor
    // is opened. Loading a VST runs its DLL initialisation under the Windows
    // loader lock, which some plug-ins hold for 20-40 s (Supertone Clear).
    // Every other thread that loads a DLL or starts a thread waits for it:
    // the GUI froze opening a file dialog, and MOX froze starting TX.
    if (slot.bypassed && !evenIfBypassed) {
        return;
    }
    slot.loading = true;
    slot.fault.clear();
    LoadJob job;
    job.id         = slot.id;
    job.info       = slot.info;
    job.sampleRate = rate;
    job.statePath  = statePathFor(slot.info);
    {
        const std::lock_guard<std::mutex> lock(m_jobMutex);
        m_jobs.push_back(std::move(job));
    }
    m_jobCv.notify_one();
}

void VstChain::reloadAll(bool rateChanged)
{
    for (size_t i = 0; i < m_slots.size(); ++i) {
        Slot& slot = m_slots[i];
        if (!slot.enabled) {
            continue;
        }
        if (slot.runtime && !rateChanged) {
            continue;   // same rate: keep the instance and its editor
        }
        if (slot.runtime) {
            std::shared_ptr<IVstRuntime> stale = std::move(slot.runtime);
            slot.runtime.reset();
            publishSnapshot();
            retireRuntime(std::move(stale), statePathFor(slot.info));
        }
        slot.fault.clear();
        queueLoad(slot);
        emit entryStatusChanged(static_cast<int>(i));
    }
}

void VstChain::loadWorker(std::stop_token stop)
{
    std::unique_lock<std::mutex> lock(m_jobMutex);
    while (m_jobCv.wait(lock, stop, [this] { return !m_jobs.empty(); })) {
        LoadJob job = std::move(m_jobs.front());
        m_jobs.pop_front();
        lock.unlock();

        QString error;
        std::unique_ptr<IVstRuntime> runtime;
        if (m_factory) {
            runtime = m_factory(job.info, job.sampleRate, kMaxBlock, &error);
        } else {
            error = QStringLiteral("no runtime factory");
        }
        if (runtime) {
            // Always route the state path through the runtime, even before a
            // file exists: the bridge remembers it for its own auto-saves, and
            // those write straight to that path, so the folder has to exist
            // before the first editor close, not just before our own save.
            QDir().mkpath(QFileInfo(job.statePath).absolutePath());
            runtime->loadState(job.statePath);
            if (m_scope.compare(QStringLiteral("tx"), Qt::CaseInsensitive) == 0
                || job.info.bitness == Bitness::X86) {
                runtime->setProcessGraceMs(kDeepRingProcessGraceMs);
            }
        } else if (error.isEmpty()) {
            error = QStringLiteral("failed to load");
        }

        std::shared_ptr<IVstRuntime> shared(std::move(runtime));
        const quint64 id   = job.id;
        const int     rate = job.sampleRate;
        QMetaObject::invokeMethod(
            this,
            [this, id, rate, shared, error] { onLoadFinished(id, rate, shared, error); },
            Qt::QueuedConnection);

        lock.lock();
    }
}

void VstChain::onLoadFinished(quint64 id, int sampleRate,
                              std::shared_ptr<IVstRuntime> runtime, const QString& error)
{
    const int index = indexOf(id);
    if (index < 0) {
        return;   // entry removed while loading; `runtime` dies here, on this thread
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    slot.loading = false;
    if (!runtime) {
        slot.editorPending = false;
        slot.fault = error;
        qCWarning(lcVst) << m_scope << "load failed:" << displayName(slot.info) << error;
        emit entryStatusChanged(index);
        return;
    }
    if (sampleRate != static_cast<int>(m_sampleRate.load(std::memory_order_relaxed))) {
        runtime.reset();   // built for a rate we no longer run at
        queueLoad(slot);
        return;
    }
    auto live  = std::make_shared<Live>();   // fresh atomics per instance
    live->id   = slot.id;
    live->name = displayName(slot.info);
    live->latency.store(runtime->latencySamples(), std::memory_order_relaxed);
    slot.live    = std::move(live);
    slot.runtime = std::move(runtime);
    slot.fault.clear();
    publishSnapshot();
    emit entryStatusChanged(index);
    if (slot.editorPending) {
        slot.editorPending = false;
        openEditor(index, slot.editorOwner);
    }
}

void VstChain::onProcessFault(quint64 id)
{
    const int index = indexOf(id);
    if (index < 0) {
        return;
    }
    Slot& slot = m_slots[static_cast<size_t>(index)];
    slot.fault = QStringLiteral("%1: process fault").arg(displayName(slot.info));
    qCWarning(lcVst) << m_scope << "entry fault:" << slot.fault;
    std::shared_ptr<IVstRuntime> broken = std::move(slot.runtime);
    slot.runtime.reset();
    publishSnapshot();
    retireRuntime(std::move(broken), statePathFor(slot.info));
    emit entryStatusChanged(index);
}

} // namespace AetherSDR::vst
