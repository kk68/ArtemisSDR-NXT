// Standalone test harness for the VST plug-in chain (src/core/vst/).
// Build: produced by CMake as `vst_chain_test`. No plug-ins or bridge are
// needed — a FakeRuntime is injected through the chain's RuntimeFactory.
// Mirrors ArtemisSDR-Next's RxVstChainInsertSinkTests.
// Exit code 0 on all pass, 1 on any failure.

#include "core/vst/VstAsyncStage.h"
#include "core/vst/VstChain.h"
#include "core/vst/VstPluginScanner.h"
#include "core/vst/VstTypes.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace AetherSDR::vst;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-56s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

bool near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

// ---------------------------------------------------------------------
// FakeRuntime + factory
// ---------------------------------------------------------------------

struct FakeStats {
    std::atomic<int> created{0};
    std::atomic<int> destroyed{0};
    std::atomic<int> saves{0};
    std::vector<QString> order;        // process() call order (main thread only)
    std::vector<int>     frameSizes;   // frames per process() call
};

struct FakeSpec {
    float gain{1.0f};
    bool  failProcess{false};
    bool  nonFinite{false};
    int   latency{0};
    int   delayMs{0};   // a bridged plug-in that grinds: sleep per process() call
};

class FakeRuntime final : public IVstRuntime {
public:
    FakeRuntime(QString name, FakeSpec spec, FakeStats* stats)
        : m_name(std::move(name)), m_spec(spec), m_stats(stats),
          m_hist(static_cast<size_t>(kHistSamples), 0.0f)
    {
        ++m_stats->created;
    }
    ~FakeRuntime() override { ++m_stats->destroyed; }

    bool process(const float* in, float* out, int frames) noexcept override
    {
        if (m_spec.failProcess) {
            return false;   // IVstRuntime::process is noexcept: a fault is a false return
        }
        if (m_spec.delayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_spec.delayMs));
        }
        m_stats->order.push_back(m_name);
        m_stats->frameSizes.push_back(frames);
        // A real plug-in that reports latency L has its audio for source
        // sample s at output position s+L. Honour that here so tests of the
        // chain's latency handling exercise the timing, not just the number.
        const qint64 latSamples = static_cast<qint64>(m_spec.latency) * 2;
        for (int i = 0; i < frames * 2; ++i) {
            const qint64 src = m_cursor - latSamples + i;
            const float delayed = latSamples > 0
                ? (src >= 0 ? m_hist[static_cast<size_t>(src % kHistSamples)] : 0.0f)
                : in[i];
            m_hist[static_cast<size_t>(m_cursor % kHistSamples)] = in[i];
            out[i] = delayed * m_spec.gain;
            ++m_cursor;
        }
        if (m_spec.nonFinite && frames >= 2) {
            out[0] = std::numeric_limits<float>::quiet_NaN();
            out[1] = std::numeric_limits<float>::infinity();
            out[2] = 100.0f;
            out[3] = -100.0f;
        }
        return true;
    }
    int  latencySamples() const noexcept override { return m_spec.latency; }
    bool openEditor(const QString&, void*) override { m_editorOpen = true; return true; }
    void closeEditor() override { m_editorOpen = false; }
    bool isEditorOpen() const override { return m_editorOpen; }
    bool saveState(const QString&) override { ++m_stats->saves; return true; }
    bool loadState(const QString&) override { return false; }
    void setProcessGraceMs(int) override {}

private:
    static constexpr int kHistSamples = 32768;   // stereo samples; far more than any test latency
    QString    m_name;
    FakeSpec   m_spec;
    FakeStats* m_stats;
    std::vector<float> m_hist;   // the plug-in's own latency line (see process)
    qint64     m_cursor{0};
    bool       m_editorOpen{false};
};

// Factory keyed on the plug-in file stem: "broken*" fails process(),
// "nan*" emits non-finite output, "missing*" fails to load, "lat<N>*"
// reports N samples of latency, "slow*" sleeps 75 ms per block; everything
// else is a 2x gain stage.
RuntimeFactory makeFactory(FakeStats* stats, float gain = 2.0f)
{
    return [stats, gain](const PluginInfo& info, int, int, QString* error) -> std::unique_ptr<IVstRuntime> {
        const QString stem = QFileInfo(info.path).completeBaseName();
        if (stem.startsWith(QStringLiteral("missing"))) {
            *error = QStringLiteral("VST plug-in path not found: %1").arg(info.path);
            return nullptr;
        }
        FakeSpec spec;
        spec.gain        = gain;
        spec.failProcess = stem.startsWith(QStringLiteral("broken"));
        spec.nonFinite   = stem.startsWith(QStringLiteral("nan"));
        if (stem.startsWith(QStringLiteral("lat"))) {
            spec.latency = stem.mid(3).toInt();
        }
        if (stem.startsWith(QStringLiteral("slow"))) {
            spec.delayMs = 75;
        }
        // Emulate a real load taking a moment so the publication path is
        // exercised for real (the result crosses back via the event loop).
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return std::make_unique<FakeRuntime>(stem, spec, stats);
    };
}

// Bitness stays Unknown by default; the chain's PE probe on a fake path
// leaves it Unknown, which hosts synchronously like an X64 entry.
PluginInfo plugin(const QString& path, Format format = Format::Vst3, Bitness bitness = Bitness::Unknown)
{
    PluginInfo info;
    info.path    = path;
    info.format  = format;
    info.name    = QFileInfo(path).completeBaseName();
    info.bitness = bitness;
    return info;
}

template <typename Pred>
bool waitUntil(Pred pred, int timeoutMs = 2000)
{
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool allSettled(const VstChain& chain)
{
    for (const VstChain::Entry& e : chain.entries()) {
        if (e.enabled && (e.status == EntryStatus::Loading || e.status == EntryStatus::Off)) {
            return false;
        }
    }
    return true;
}

std::vector<float> stereo(int frames, float l = 0.1f, float r = 0.2f)
{
    std::vector<float> buf(static_cast<size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
        buf[i * 2]     = l;
        buf[i * 2 + 1] = r;
    }
    return buf;
}

// ---------------------------------------------------------------------
// Chain tests
// ---------------------------------------------------------------------

void testDryPaths()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3")));
    chain.prepare(48000.0);
    report("entry becomes Ready via background load", waitUntil([&] { return allSettled(chain); })
           && chain.entries().at(0).status == EntryStatus::Ready);

    std::vector<float> buf = stereo(64);
    chain.process(buf.data(), 64, 2);   // enabled defaults to false
    report("disabled chain leaves the block dry", near(buf[0], 0.1f) && near(buf[1], 0.2f));

    chain.setEnabled(true);
    chain.setBypassed(true);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("master bypass leaves the block dry", near(buf[0], 0.1f) && near(buf[1], 0.2f));

    chain.setBypassed(false);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("enabled chain applies the stage", near(buf[0], 0.2f) && near(buf[1], 0.4f));

    buf = stereo(64);
    chain.process(buf.data(), 64, 1);
    report("mono block is a no-op", near(buf[0], 0.1f));

    VstChain empty(QStringLiteral("rx"), makeFactory(&stats));
    empty.setEnabled(true);
    empty.prepare(48000.0);
    buf = stereo(64);
    empty.process(buf.data(), 64, 2);
    report("empty chain leaves the block dry", near(buf[0], 0.1f) && near(buf[1], 0.2f));
}

void testMissingPlugin()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/missing.vst3")));
    const bool settled = waitUntil([&] { return allSettled(chain); });
    const VstChain::Entry e = chain.entries().at(0);
    report("missing plug-in ends in Fault", settled && e.status == EntryStatus::Fault,
           e.fault.toStdString());
    report("fault text names the missing path", e.fault.contains(QStringLiteral("path not found")));
    std::vector<float> buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("missing plug-in falls back dry", near(buf[0], 0.1f) && near(buf[1], 0.2f));
    report("latency ignores faulted entries", chain.latencySamples() == 0);
}

void testBypassedEntriesLoadLazily()
{
    // A bypassed plug-in must not be loaded at start-up: a VST's DLL init
    // runs under the Windows loader lock and froze the whole app for 20-40 s.
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.prepare(48000.0);
    QJsonObject alpha{{QStringLiteral("path"), QStringLiteral("C:/fake/alpha.vst3")},
                      {QStringLiteral("format"), QStringLiteral("vst3")},
                      {QStringLiteral("bypassed"), true}, {QStringLiteral("enabled"), true}};
    QJsonObject beta{{QStringLiteral("path"), QStringLiteral("C:/fake/beta.vst3")},
                     {QStringLiteral("format"), QStringLiteral("vst3")},
                     {QStringLiteral("bypassed"), false}, {QStringLiteral("enabled"), true}};
    chain.fromJson(QJsonObject{{QStringLiteral("enabled"), true},
                               {QStringLiteral("entries"), QJsonArray{alpha, beta}}});
    waitUntil([&] { return allSettled(chain); });
    report("only the active entry is loaded at restore", stats.created.load() == 1);
    report("unloaded bypassed entry reports Bypassed",
           chain.entries().at(0).status == EntryStatus::Bypassed);

    chain.setEntryBypassed(0, false);
    waitUntil([&] { return chain.entries().at(0).status == EntryStatus::Ready; });
    report("un-bypassing loads the entry", stats.created.load() == 2
           && chain.entries().at(0).status == EntryStatus::Ready);
}

void testOrderAndBypass()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3")));
    chain.addEntry(plugin(QStringLiteral("C:/fake/beta.dll"), Format::Vst2));
    waitUntil([&] { return allSettled(chain); });

    stats.order.clear();
    std::vector<float> buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("entries process in order", stats.order == std::vector<QString>{QStringLiteral("alpha"), QStringLiteral("beta")});
    report("two 2x stages compose to 4x", near(buf[0], 0.4f) && near(buf[1], 0.8f));

    chain.setEntryBypassed(0, true);
    stats.order.clear();
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("bypassed entry is skipped", stats.order == std::vector<QString>{QStringLiteral("beta")}
           && near(buf[0], 0.2f));
    report("bypassed entry reports Bypassed", chain.entries().at(0).status == EntryStatus::Bypassed);
    chain.setEntryBypassed(0, false);

    chain.setEntryEnabled(1, false);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("disabled entry is skipped", near(buf[0], 0.2f)
           && chain.entries().at(1).status == EntryStatus::Off);
    chain.setEntryEnabled(1, true);

    // moveEntry is a pure reorder: no reload, same runtime objects.
    const int createdBefore = stats.created.load();
    chain.moveEntry(1, 0);
    stats.order.clear();
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("moveEntry reorders processing", stats.order == std::vector<QString>{QStringLiteral("beta"), QStringLiteral("alpha")});
    report("moveEntry does not reload runtimes", stats.created.load() == createdBefore
           && stats.destroyed.load() == 0);
    report("entries() reflects the new order", chain.entries().at(0).name == QStringLiteral("beta"));

    // removeEntry unloads on the GUI thread with a state save.
    const int savesBefore = stats.saves.load();
    chain.removeEntry(0);
    report("removeEntry destroys the runtime after the swap", stats.destroyed.load() == 1
           && stats.saves.load() == savesBefore + 1);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("remaining entry still processes", near(buf[0], 0.2f));
}

void testFaultFailsOpen()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/broken.vst3")));
    chain.addEntry(plugin(QStringLiteral("C:/fake/good.vst3")));
    waitUntil([&] { return allSettled(chain); });

    std::vector<float> buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("faulting entry fails open, the rest continues", near(buf[0], 0.2f) && near(buf[1], 0.4f));

    const bool faulted = waitUntil([&] { return chain.entries().at(0).status == EntryStatus::Fault; });
    const VstChain::Entry broken = chain.entries().at(0);
    report("fault is published to the GUI thread", faulted && broken.fault.contains(QStringLiteral("process fault")),
           broken.fault.toStdString());
    report("faulted runtime is unloaded", stats.destroyed.load() == 1);

    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("chain keeps running after the fault", near(buf[0], 0.2f));
}

void testWetMixAndSanitise()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3")));
    waitUntil([&] { return allSettled(chain); });

    chain.setWetMix(0.0f);
    std::vector<float> buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("wet mix 0 is dry", near(buf[0], 0.1f) && near(buf[1], 0.2f));

    chain.setWetMix(0.5f);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("wet mix 0.5 is the midpoint", near(buf[0], 0.15f) && near(buf[1], 0.3f));

    chain.setWetMix(1.0f);
    buf = stereo(64);
    chain.process(buf.data(), 64, 2);
    report("wet mix 1 is fully wet", near(buf[0], 0.2f) && near(buf[1], 0.4f));

    chain.setWetMix(7.0f);
    report("wet mix is clamped to 0..1", near(chain.wetMix(), 1.0f));

    VstChain nan(QStringLiteral("rx"), makeFactory(&stats));
    nan.setEnabled(true);
    nan.prepare(48000.0);
    nan.addEntry(plugin(QStringLiteral("C:/fake/nan.vst3")));
    waitUntil([&] { return allSettled(nan); });
    buf = stereo(64);
    nan.process(buf.data(), 64, 2);
    report("non-finite output is sanitised to 0", buf[0] == 0.0f && buf[1] == 0.0f);
    report("output is clamped to +-8", near(buf[2], 8.0f) && near(buf[3], -8.0f));
}

void testSlicing()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3")));
    waitUntil([&] { return allSettled(chain); });

    const int frames = VstChain::kMaxBlock * 2 + 1808;
    std::vector<float> buf = stereo(frames);
    stats.frameSizes.clear();
    chain.process(buf.data(), frames, 2);
    report("frames above maxBlock are sliced",
           stats.frameSizes == std::vector<int>{VstChain::kMaxBlock, VstChain::kMaxBlock, 1808});
    bool allWet = true;
    for (int i = 0; i < frames; ++i) {
        allWet = allWet && near(buf[i * 2], 0.2f) && near(buf[i * 2 + 1], 0.4f);
    }
    report("every slice is processed", allWet);
}

void testJsonAndState()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.setWetMix(0.75f);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3")));
    chain.addEntry(plugin(QStringLiteral("C:/fake/beta.dll"), Format::Vst2));
    chain.addEntry(plugin(QStringLiteral("C:/fake/lat64.vst3")));
    chain.setEntryBypassed(1, true);
    waitUntil([&] { return allSettled(chain); });
    report("latency sums the active entries", chain.latencySamples() == 64);

    const QJsonObject json = chain.toJson();
    report("toJson carries version, masters and entries",
           json.value(QStringLiteral("version")).toInt() == 1
           && json.value(QStringLiteral("enabled")).toBool()
           && near(static_cast<float>(json.value(QStringLiteral("wetMix")).toDouble()), 0.75f)
           && json.value(QStringLiteral("entries")).toArray().size() == 3
           && json.value(QStringLiteral("entries")).toArray().at(1).toObject().value(QStringLiteral("format")).toString() == QStringLiteral("vst2")
           && json.value(QStringLiteral("entries")).toArray().at(1).toObject().value(QStringLiteral("bypassed")).toBool());

    VstChain copy(QStringLiteral("rx"), makeFactory(&stats));
    copy.fromJson(json);
    report("fromJson/toJson round-trips", copy.toJson() == json,
           QJsonDocument(copy.toJson()).toJson(QJsonDocument::Compact).toStdString());

    // Re-applying the same JSON keeps loaded runtimes (reconcile, not reload).
    const int createdBefore = stats.created.load();
    chain.fromJson(json);
    report("fromJson keeps matching runtimes", stats.created.load() == createdBefore
           && stats.destroyed.load() == 0);

    const QString a = chain.statePathFor(QStringLiteral("C:/plugins/Denoiser.dll"));
    const QString b = chain.statePathFor(QStringLiteral("C:/other/Denoiser.dll"));
    const QString a2 = chain.statePathFor(QStringLiteral("c:/PLUGINS/denoiser.DLL"));
    report("statePathFor differs per path", a != b);
    report("statePathFor is case-stable", a.compare(a2, Qt::CaseInsensitive) == 0);
    report("statePathFor shape", a.endsWith(QStringLiteral(".vststate"))
           && a.contains(QStringLiteral("Denoiser-"))
           && a.contains(QStringLiteral("vst-state"))
           && a.contains(QStringLiteral("rx")), a.toStdString());
    VstChain tx(QStringLiteral("tx"), makeFactory(&stats));
    report("statePathFor is scoped", tx.statePathFor(QStringLiteral("C:/plugins/Denoiser.dll")) != a);

    // Two plug-ins out of one shell module: distinct state files, and the
    // class travels through JSON so a restore reloads the same plug-in.
    PluginInfo ns1;
    ns1.path     = QStringLiteral("C:/plugins/WaveShell1-VST3 14.12_x64.vst3");
    ns1.name     = QStringLiteral("NS1 Stereo");
    ns1.classUid = QStringLiteral("565354414E53536E7331207374657265");
    PluginInfo heq = ns1;
    heq.name     = QStringLiteral("H-EQ Stereo");
    heq.classUid = QStringLiteral("5653544845515368-eq");
    const QString sNs1 = chain.statePathFor(ns1);
    const QString sHeq = chain.statePathFor(heq);
    report("statePathFor separates classes of one module",
           sNs1 != sHeq && sNs1 != chain.statePathFor(ns1.path) && sNs1.contains(QStringLiteral("NS1 Stereo-")),
           sNs1.toStdString());
    PluginInfo ns1Upper = ns1;
    ns1Upper.classUid = ns1.classUid.toLower();
    report("statePathFor is case-stable on the class", chain.statePathFor(ns1Upper) == sNs1);

    VstChain shell(QStringLiteral("rx"), makeFactory(&stats));
    shell.prepare(48000.0);
    shell.addEntry(ns1);
    shell.addEntry(heq);
    waitUntil([&] { return allSettled(shell); });
    const QJsonObject shellJson = shell.toJson();
    const QJsonArray shellEntries = shellJson.value(QStringLiteral("entries")).toArray();
    report("toJson carries classUid and name",
           shellEntries.size() == 2
           && shellEntries.at(0).toObject().value(QStringLiteral("classUid")).toString() == ns1.classUid
           && shellEntries.at(0).toObject().value(QStringLiteral("name")).toString() == ns1.name
           && shellEntries.at(1).toObject().value(QStringLiteral("classUid")).toString() == heq.classUid);
    VstChain shellCopy(QStringLiteral("rx"), makeFactory(&stats));
    shellCopy.fromJson(shellJson);
    const QList<VstChain::Entry> restored = shellCopy.entries();
    report("fromJson restores classUid and name per entry",
           restored.size() == 2 && restored[0].classUid == ns1.classUid && restored[0].name == ns1.name
           && restored[1].classUid == heq.classUid && restored[1].name == heq.name);
    const int shellCreated = stats.created.load();
    shell.fromJson(shellJson);
    report("fromJson matches entries on classUid", stats.created.load() == shellCreated);
    QJsonObject swapped = shellJson;
    QJsonArray swappedEntries = shellEntries;
    QJsonObject first = swappedEntries.at(0).toObject();
    first[QStringLiteral("classUid")] = QStringLiteral("0000000000000000000000000000FFFF");
    swappedEntries.replace(0, first);
    swapped[QStringLiteral("entries")] = swappedEntries;
    shell.fromJson(swapped);
    waitUntil([&] { return allSettled(shell); });
    report("a different classUid on the same path is a new load", stats.created.load() == shellCreated + 1);
}

// AudioEngine restores both chains from one settings store and writes both
// back on every mastersChanged / entriesChanged. fromJson() fires those
// signals synchronously, so restoring RX first used to write the still-empty
// TX chain over its stored document before TX was read: the TX rack came up
// empty on every start while RX survived (KK68, 2026-09-22). The engine now
// reads both documents before applying either and holds saves off while it
// applies. This pins the two facts that rule out the regression.
void testRestoreOrderKeepsSecondChain()
{
    FakeStats stats;
    QMap<QString, QString> store;   // stands in for AppSettings
    bool loading = false;

    auto seed = [&](const char* key, const char* scope) {
        VstChain source(QString::fromLatin1(scope), makeFactory(&stats));
        source.setEnabled(true);
        source.prepare(48000.0);
        source.addEntry(plugin(QStringLiteral("C:/fake/%1.vst3").arg(QLatin1String(scope))));
        waitUntil([&] { return allSettled(source); });
        store.insert(QLatin1String(key),
                     QString::fromUtf8(QJsonDocument(source.toJson()).toJson(QJsonDocument::Compact)));
    };
    seed("VstChainRx", "rx");
    seed("VstChainTx", "tx");

    VstChain rx(QStringLiteral("rx"), makeFactory(&stats));
    VstChain tx(QStringLiteral("tx"), makeFactory(&stats));
    int saves = 0;
    auto save = [&] {
        if (loading) return;
        ++saves;
        store.insert(QStringLiteral("VstChainRx"), QString::fromUtf8(QJsonDocument(rx.toJson()).toJson(QJsonDocument::Compact)));
        store.insert(QStringLiteral("VstChainTx"), QString::fromUtf8(QJsonDocument(tx.toJson()).toJson(QJsonDocument::Compact)));
    };
    for (VstChain* chain : {&rx, &tx}) {
        QObject::connect(chain, &VstChain::entriesChanged, chain, save);
        QObject::connect(chain, &VstChain::mastersChanged, chain, save);
        QObject::connect(chain, &VstChain::entryStatusChanged, chain, [&](int) { save(); });
    }
    auto entriesIn = [&](const char* key) {
        return QJsonDocument::fromJson(store.value(QLatin1String(key)).toUtf8())
            .object().value(QStringLiteral("entries")).toArray().size();
    };

    // Fact 1: applying a document fires the save wiring synchronously, so a
    // restore that reads the second document only after applying the first
    // reads what the first one's saves just wrote.
    rx.fromJson(QJsonDocument::fromJson(store.value(QStringLiteral("VstChainRx")).toUtf8()).object());
    report("fromJson fires the save wiring synchronously", saves > 0);
    report("restoring RX before reading TX clobbers the stored TX document", entriesIn("VstChainTx") == 0);

    // Fact 2: the engine's order — read both, then apply under a guard —
    // restores the second chain intact and writes nothing while doing so.
    seed("VstChainTx", "tx");
    const QByteArray rawRx = store.value(QStringLiteral("VstChainRx")).toUtf8();
    const QByteArray rawTx = store.value(QStringLiteral("VstChainTx")).toUtf8();
    saves = 0;
    loading = true;
    rx.fromJson(QJsonDocument::fromJson(rawRx).object());
    tx.fromJson(QJsonDocument::fromJson(rawTx).object());
    loading = false;
    report("reading both documents first restores the TX chain", tx.entries().size() == 1
           && tx.entries().at(0).name == QStringLiteral("tx") && tx.isEnabled());
    report("restore under the load guard writes nothing", saves == 0 && entriesIn("VstChainTx") == 1);
    waitUntil([&] { return allSettled(rx) && allSettled(tx); });
}


// The Wet knob below 100% must blend the original audio with the processed
// audio at the SAME source time, not mix in a raw copy that arrives the
// plug-in's reported latency early. The operator's report: Wet 85% on a
// bridged NS1, "I can HEAR BOTH" (ANAN bench 2026-11-16). A single click
// separates the two behaviours exactly: unaligned, it smears into two peaks
// (half raw at its own frame, half processed L later); aligned, one peak at
// frame+L carrying dry + wet together.
void testWetMixAlignsDryToWet()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/lat128.vst3"), Format::Vst3, Bitness::X64));
    waitUntil([&] { return allSettled(chain); });
    chain.setWetMix(0.5f);

    auto clickRun = [&chain](int frames, int click) {
        std::vector<float> buf(static_cast<size_t>(frames) * 2, 0.0f);
        buf[click * 2]     = 1.0f;
        buf[click * 2 + 1] = -1.0f;
        chain.process(buf.data(), frames, 2);
        int peaks = 0;
        for (int f = 0; f < frames; ++f) {
            if (std::fabs(buf[f * 2]) > 1e-4f || std::fabs(buf[f * 2 + 1]) > 1e-4f) {
                ++peaks;
            }
        }
        const bool aligned = near(buf[(click + 128) * 2], 1.5f)
                          && near(buf[(click + 128) * 2 + 1], -1.5f);
        const bool noPreEcho = buf[click * 2] == 0.0f && buf[click * 2 + 1] == 0.0f;
        return std::make_pair(aligned && noPreEcho && peaks == 1,
                              "peaks=" + std::to_string(peaks)
                                  + " atClick=" + std::to_string(buf[click * 2])
                                  + " atClick+lat=" + std::to_string(buf[(click + 128) * 2]));
    };

    const auto [ok1, detail1] = clickRun(2048, 1000);
    report("wet mix blends the dry at the plug-in's delay", ok1, detail1);

    // Same stream, second click 2048 frames later without a gap: the
    // history cursor keeps counting, so the blend is aligned exactly the
    // same way at absolute frame 3000.
    const auto [ok2, detail2] = clickRun(2048, 1000);
    report("a continuing feed stays aligned", ok2, detail2);

    // A gap over the stale-feed window (TX bypass, rack OFF) restarts the
    // timeline: the loud-then-silent run below must place the wet tail's
    // OWN 128-frame delay at 2·0.5·1.0 = 1.0 under silent dry. A stale dry
    // history would lift those frames to 0.5·1.0 + 0.5·2.0 = 1.5 by mixing
    // in audio from before the pause.
    std::vector<float> loud = stereo(2048, 1.0f, 1.0f);
    chain.process(loud.data(), 2048, 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(650));
    std::vector<float> quiet(2048 * 2, 0.0f);
    chain.process(quiet.data(), 2048, 2);
    const bool tailWetOnly   = near(quiet[0], 1.0f) && near(quiet[1], 1.0f);
    const bool tailNotStale  = !near(quiet[0], 1.5f);
    const bool tailEndsClean = near(quiet[256 * 2], 0.0f);
    report("a stale gap restarts the aligned-dry timeline",
           tailWetOnly && tailNotStale && tailEndsClean,
           "f0=" + std::to_string(quiet[0]) + " f256=" + std::to_string(quiet[256 * 2]));
}

// ---------------------------------------------------------------------
// Async stage tests (bridged x86 entries)
// ---------------------------------------------------------------------

constexpr int kBlock       = 64;                                        // the TX DSP cycle
constexpr int kPrimeBlocks = VstAsyncStage::kPrimeFrames / kBlock;      // 64 blocks of primed silence

// (value, -value) per frame so a popped block identifies the call that pushed it.
void fillBlock(std::vector<float>& buf, float value)
{
    for (int i = 0; i < kBlock; ++i) {
        buf[i * 2]     = value;
        buf[i * 2 + 1] = -value;
    }
}

bool blockIs(const std::vector<float>& buf, float value)
{
    for (int i = 0; i < kBlock; ++i) {
        if (!near(buf[i * 2], value) || !near(buf[i * 2 + 1], -value)) {
            return false;
        }
    }
    return true;
}

// Roughly real-time pacing for 64-frame blocks (1.33 ms at 48 kHz) without
// depending on the OS sleep granularity: yield until a millisecond passed.
void paceOneBlock()
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
    while (std::chrono::steady_clock::now() < until) {
        std::this_thread::yield();
    }
}

void testAsyncStageProcessesThroughWorker()
{
    std::atomic<int> chunks{0};
    VstAsyncStage stage(QStringLiteral("rx"), [&chunks](float* chunk, int frames) {
        ++chunks;
        for (int i = 0; i < frames * VstAsyncStage::kChannels; ++i) {
            chunk[i] *= 2.0f;
        }
    });
    report("async pipeline latency is chunk + prime",
           stage.latencySamples() == VstAsyncStage::kChunkFrames + VstAsyncStage::kPrimeFrames);

    std::vector<float> buf(kBlock * 2);
    bool primeSilent = true;
    bool delayedWet  = true;
    const int calls = 160;
    for (int call = 1; call <= calls; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
        if (call <= kPrimeBlocks) {
            primeSilent = primeSilent && blockIs(buf, 0.0f);
        } else {
            // The wet stream is the input delayed by exactly the primed
            // reserve: this pop is the doubled block pushed 64 calls ago.
            delayedWet = delayedWet && blockIs(buf, 2.0f * static_cast<float>(call - kPrimeBlocks));
        }
        paceOneBlock();
    }
    report("fresh feed starts with the primed silence", primeSilent);
    report("output is the processed input delayed by the prime", delayedWet);
    report("keeping up never latches", !stage.isDryLatched() && stage.underrunBlocks() == 0
           && stage.droppedFrames() == 0);
    report("worker consumed whole chunks",
           chunks.load() >= (calls * kBlock - VstAsyncStage::kChunkFrames) / VstAsyncStage::kChunkFrames
           && chunks.load() <= calls * kBlock / VstAsyncStage::kChunkFrames);
}

void testAsyncStageStarvationLatches()
{
    VstAsyncStage stage(QStringLiteral("tx"), [](float* chunk, int frames) {
        std::this_thread::sleep_for(std::chrono::milliseconds(75));   // grinding bridged plug-in
        for (int i = 0; i < frames * VstAsyncStage::kChannels; ++i) {
            chunk[i] *= 2.0f;
        }
    });

    std::vector<float> buf(kBlock * 2);
    bool primeSilent = true;
    bool alignedDry  = true;
    int  latchedAt   = -1;
    for (int call = 1; call <= 96; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
        if (call <= kPrimeBlocks) {
            primeSilent = primeSilent && blockIs(buf, 0.0f);
        } else if (latchedAt < 0 && stage.isDryLatched()) {
            latchedAt = call;
        }
        if (latchedAt > 0) {
            // Time-aligned dry: the block pushed 64 calls ago, undoubled -
            // never the current block (a broken immediate-dry fallback).
            alignedDry = alignedDry && blockIs(buf, static_cast<float>(call - kPrimeBlocks));
        }
    }
    report("starved worker keeps the primed silence", primeSilent);
    report("exhausted reserve latches to the time-aligned dry ring",
           latchedAt >= kPrimeBlocks + 1 && alignedDry && stage.underrunBlocks() > 0,
           "latched at call " + std::to_string(latchedAt));

    // The in-flight chunk lands on the wet ring meanwhile; the latch must
    // not flip back to it for the rest of this feed.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    bool stayedDry = true;
    for (int call = 97; call <= 128; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
        stayedDry = stayedDry && stage.isDryLatched() && blockIs(buf, static_cast<float>(call - kPrimeBlocks));
    }
    report("latch never oscillates back to wet within the feed", stayedDry);

    // A gap of more than a second is a new feed: fresh prime, latch cleared.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    fillBlock(buf, 500.0f);
    stage.process(buf.data(), kBlock);
    report("next feed after a >1 s gap clears the latch and re-primes", !stage.isDryLatched() && blockIs(buf, 0.0f));

    // beginFeed() forces the same without waiting.
    for (int call = 1; call <= 80; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
    }
    const bool relatched = stage.isDryLatched();
    stage.beginFeed();
    fillBlock(buf, 600.0f);
    stage.process(buf.data(), kBlock);
    report("beginFeed clears the latch and re-primes", relatched && !stage.isDryLatched() && blockIs(buf, 0.0f));
}

void testAsyncStageReprimeDoesNotLatch()
{
    VstAsyncStage stage(QStringLiteral("tx"), [](float* chunk, int frames) {
        for (int i = 0; i < frames * VstAsyncStage::kChannels; ++i) {
            chunk[i] *= 2.0f;
        }
    });
    std::vector<float> buf(kBlock * 2);
    bool wetBefore = true;
    for (int call = 1; call <= 96; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
        if (call > kPrimeBlocks) {
            wetBefore = wetBefore && blockIs(buf, 2.0f * static_cast<float>(call - kPrimeBlocks));
        }
        paceOneBlock();
    }
    report("wet flows before the topology change", wetBefore && !stage.isDryLatched());

    // The exact operation that used to empty the wet ring mid-feed.
    const int reprimeCall = 96;
    stage.reprime();
    bool neverLatched = true;
    bool primedAgain  = true;
    bool wetResumed   = true;
    for (int call = reprimeCall + 1; call <= reprimeCall + 96; ++call) {
        fillBlock(buf, static_cast<float>(call));
        stage.process(buf.data(), kBlock);
        neverLatched = neverLatched && !stage.isDryLatched();
        if (call <= reprimeCall + kPrimeBlocks) {
            primedAgain = primedAgain && blockIs(buf, 0.0f);   // both timelines restart with silence
        } else {
            wetResumed = wetResumed && blockIs(buf, 2.0f * static_cast<float>(call - kPrimeBlocks));
        }
        paceOneBlock();
    }
    report("reprime never trips the starvation latch", neverLatched && stage.underrunBlocks() == 0);
    report("reprime restarts both timelines with the fixed reserve", primedAgain);
    report("wet resumes after the reprime with the new timeline", wetResumed);
}

// Block value for call `call` in the chain-level feeds: distinct per call
// (well above the 1e-4 comparison tolerance) yet small enough that the
// chain's +-8 output clamp never touches it after a 4x gain.
float blockValue(int call)
{
    return 0.0005f * static_cast<float>(call);
}

// Feeds paced 64-frame blocks numbered from `first` until the chain pops
// `gain` x the block pushed kPrimeBlocks + delayBlocks calls earlier, or
// `budget` calls pass. `delayBlocks` is the summed reported latency of the
// chain's entries, in blocks: a latency-honest runtime (see FakeRuntime)
// delivers the blend that much further behind the pipeline reserve too.
// Reports the call at which that happened (-1: never), whether the chain
// latched dry meanwhile and the last popped sample for diagnostics.
struct FeedResult {
    int   convergedAt{-1};
    bool  latched{false};
    float lastSample{0.0f};

    std::string detail() const
    {
        return "converged at call " + std::to_string(convergedAt)
            + (latched ? " (latched)" : "") + " last=" + std::to_string(lastSample);
    }
};

FeedResult feedUntilGain(VstChain& chain, std::vector<float>& buf, int first, int budget,
                         float gain, int delayBlocks = 0)
{
    FeedResult r;
    const int totalDelay = kPrimeBlocks + delayBlocks;
    for (int call = first; call < first + budget; ++call) {
        fillBlock(buf, blockValue(call));
        chain.process(buf.data(), kBlock, 2);
        r.latched    = r.latched || chain.isAsyncDryLatched();
        r.lastSample = buf[0];
        if (call - first >= totalDelay && blockIs(buf, gain * blockValue(call - totalDelay))) {
            r.convergedAt = call;
            break;
        }
        paceOneBlock();
    }
    return r;
}

void testChainAsyncForX86()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("tx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    report("chain without entries is synchronous", !chain.isAsync());
    // lat128 = exactly two 64-frame blocks, so every blended block below is
    // uniform and the expected call offsets are exact.
    chain.addEntry(plugin(QStringLiteral("C:/fake/lat128.dll"), Format::Vst2, Bitness::X86));
    waitUntil([&] { return allSettled(chain); });
    report("x86 entry switches the chain to async", chain.isAsync()
           && chain.entries().at(0).status == EntryStatus::Ready);
    report("latency includes the async pipeline",
           chain.latencySamples() == 128 + VstAsyncStage::kPipelineLatencyFrames,
           std::to_string(chain.latencySamples()));

    std::vector<float> buf(kBlock * 2);
    FeedResult r = feedUntilGain(chain, buf, 1, 160, 2.0f, 2);
    report("async chain delivers the processed input after the prime",
           r.convergedAt == kPrimeBlocks + 2 + 1 && !r.latched, r.detail());

    // A second x86 stage mid-feed: the load publishes a new snapshot, which
    // re-primes the stage instead of emptying it.
    chain.addEntry(plugin(QStringLiteral("C:/fake/beta.dll"), Format::Vst2, Bitness::X86));
    waitUntil([&] { return allSettled(chain); });
    r = feedUntilGain(chain, buf, 1000, 160, 4.0f, 2);
    report("topology change mid-feed re-primes and does not latch", r.convergedAt > 0 && !r.latched, r.detail());

    // Bypassing one entry is a topology change too.
    chain.setEntryBypassed(1, true);
    r = feedUntilGain(chain, buf, 2000, 160, 2.0f, 2);
    report("bypass mid-feed re-primes and does not latch",
           r.convergedAt > 0 && !r.latched && !chain.isAsyncDryLatched(), r.detail());

    // Wet mix applies inside the worker against the dry delayed by the
    // entry's reported latency: 0.5·1.0 + 0.5·2.0 of the SAME source block.
    chain.setWetMix(0.5f);
    r = feedUntilGain(chain, buf, 3000, 160, 1.5f, 2);
    report("wet mix applies in async mode", r.convergedAt > 0 && !r.latched, r.detail());
    chain.setWetMix(1.0f);

    // Dropping the x86 entries returns the chain to synchronous hosting.
    chain.removeEntry(1);
    chain.removeEntry(0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/alpha.vst3"), Format::Vst3, Bitness::X64));
    waitUntil([&] { return allSettled(chain); });
    fillBlock(buf, 1.75f);
    chain.process(buf.data(), kBlock, 2);
    report("chain returns to synchronous once no x86 entry remains",
           !chain.isAsync() && blockIs(buf, 3.5f) && chain.latencySamples() == 0,
           "last=" + std::to_string(buf[0]));
}

void testChainSyncForX64()
{
    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.setEnabled(true);
    chain.prepare(48000.0);
    chain.addEntry(plugin(QStringLiteral("C:/fake/lat32.dll"), Format::Vst2, Bitness::X64));
    chain.addEntry(plugin(QStringLiteral("C:/fake/beta.vst3"), Format::Vst3, Bitness::Unknown));
    waitUntil([&] { return allSettled(chain); });
    report("x64 entries keep the chain synchronous", !chain.isAsync() && !chain.isAsyncDryLatched());
    report("synchronous latency has no pipeline term", chain.latencySamples() == 32);

    std::vector<float> buf(kBlock * 2);
    fillBlock(buf, 1.5f);
    chain.process(buf.data(), kBlock, 2);   // the reported 32-frame latency: first block lands on silence
    stats.frameSizes.clear();
    fillBlock(buf, 1.5f);
    chain.process(buf.data(), kBlock, 2);
    report("synchronous chain processes the block in the call",
           blockIs(buf, 6.0f) && stats.frameSizes == std::vector<int>{kBlock, kBlock},
           "last=" + std::to_string(buf[0]));
}

// ---------------------------------------------------------------------
// Scanner tests
// ---------------------------------------------------------------------

void touch(const QString& path, const QByteArray& bytes = "x")
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(bytes);
    }
}

QByteArray syntheticPe(quint16 machine)
{
    QByteArray pe(0x100, '\0');
    pe[0] = 'M';
    pe[1] = 'Z';
    pe[0x3C] = static_cast<char>(0x80);   // e_lfanew = 0x80
    pe[0x80] = 'P';
    pe[0x81] = 'E';
    pe[0x84] = static_cast<char>(machine & 0xFF);
    pe[0x85] = static_cast<char>(machine >> 8);
    return pe;
}

void testScanner()
{
    QTemporaryDir tmp;
    const QString root = tmp.path();
    touch(root + QStringLiteral("/Top.dll"), syntheticPe(0x8664));
    touch(root + QStringLiteral("/Top.vst3"));
    touch(root + QStringLiteral("/readme.txt"));
    touch(root + QStringLiteral("/a/A1.vst3"));
    touch(root + QStringLiteral("/a/b/Bundle3.vst3/Contents/x86_64-win/Bundle3.vst3"));   // bundle at level 3
    touch(root + QStringLiteral("/a/b/c/C4.dll"), syntheticPe(0x014c));                    // file at level 4
    touch(root + QStringLiteral("/a/b/c/Bundle4.vst3/Contents/x86-win/Bundle4.vst3"));      // bundle at level 4
    touch(root + QStringLiteral("/a/b/c/d/E5.dll"));                                          // file at level 5

    const QList<PluginInfo> found = VstPluginScanner::scan({root, root.toUpper(), root + QStringLiteral("/does-not-exist")});
    QStringList names;
    for (const PluginInfo& p : found) {
        names << p.name;
    }
    report("scanner lists files and bundles to depth 3",
           names == QStringList{QStringLiteral("A1"), QStringLiteral("Bundle3"), QStringLiteral("C4"),
                                QStringLiteral("Top"), QStringLiteral("Top")},
           names.join(',').toStdString());
    report("scanner de-duplicates roots case-insensitively", found.size() == 5);

    Format bundleFormat = Format::Vst2;
    Bitness bundleBits = Bitness::Unknown;
    Format topDll = Format::Vst3;
    Bitness topDllBits = Bitness::Unknown;
    Bitness c4Bits = Bitness::X64;
    for (const PluginInfo& p : found) {
        if (p.name == QStringLiteral("Bundle3")) {
            bundleFormat = p.format;
            bundleBits = p.bitness;
        } else if (p.name == QStringLiteral("Top") && p.path.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive)) {
            topDll = p.format;
            topDllBits = p.bitness;
        } else if (p.name == QStringLiteral("C4")) {
            c4Bits = p.bitness;
        }
    }
    report("bundle directory is Vst3 with X64 from Contents", bundleFormat == Format::Vst3 && bundleBits == Bitness::X64);
    report(".dll is Vst2 with PE bitness", topDll == Format::Vst2 && topDllBits == Bitness::X64 && c4Bits == Bitness::X86);
    report("bundle inner file is not listed separately", names.count(QStringLiteral("Bundle3")) == 1);

    report("probeBitness on a non-PE file is Unknown",
           VstPluginScanner::probeBitness(root + QStringLiteral("/Top.vst3")) == Bitness::Unknown);
    report("probeBitness on a missing file is Unknown",
           VstPluginScanner::probeBitness(root + QStringLiteral("/nope.dll")) == Bitness::Unknown);
    report("probeBitness on an x86 bundle is X86",
           VstPluginScanner::probeBitness(root + QStringLiteral("/a/b/c/Bundle4.vst3")) == Bitness::X86);
    report("defaultRoots lists the three Windows locations", VstPluginScanner::defaultRoots().size() == 3);

    // A describer expands a VST3 module into its classes (shell modules),
    // leaves a module it cannot read as its file-name row, never touches
    // .dll files, and is skipped for an unchanged module on the next scan
    // thanks to the cache file.
    int describeCalls = 0;
    QStringList describedPaths;
    const ModuleDescriber describer = [&](const QString& path) {
        ++describeCalls;
        describedPaths << QFileInfo(path).fileName();
        QList<ModuleClassInfo> classes;
        if (path.endsWith(QStringLiteral("Top.vst3"), Qt::CaseInsensitive)) {
            classes.append({QStringLiteral("AAAA0000000000000000000000000001"), QStringLiteral("NS1 Stereo"),
                            QStringLiteral("Fx|Restoration"), QStringLiteral("Waves")});
            classes.append({QStringLiteral("AAAA0000000000000000000000000002"), QStringLiteral("H-EQ Stereo"),
                            QStringLiteral("Fx|EQ"), QStringLiteral("Waves")});
        }
        return classes;
    };
    const QString cacheFile = root + QStringLiteral("/cache/vst-scan-cache.json");
    const QList<PluginInfo> expanded = VstPluginScanner::scan({root}, describer, cacheFile);
    QStringList expandedNames;
    for (const PluginInfo& p : expanded) {
        expandedNames << p.name;
    }
    report("describer expands a shell module into its classes",
           expandedNames == QStringList{QStringLiteral("A1"), QStringLiteral("Bundle3"), QStringLiteral("C4"),
                                        QStringLiteral("H-EQ Stereo"), QStringLiteral("NS1 Stereo"),
                                        QStringLiteral("Top")},
           expandedNames.join(',').toStdString());
    report("describer is asked about every VST3 module and no .dll",
           describeCalls == 3 && describedPaths.contains(QStringLiteral("Top.vst3"))
           && describedPaths.contains(QStringLiteral("A1.vst3"))
           && describedPaths.contains(QStringLiteral("Bundle3.vst3"))
           && !describedPaths.contains(QStringLiteral("Top.dll")),
           describedPaths.join(',').toStdString());
    bool classRowsOk = true;
    bool fileRowsOk = true;
    for (const PluginInfo& p : expanded) {
        if (p.name == QStringLiteral("NS1 Stereo")) {
            classRowsOk = classRowsOk && p.classUid == QStringLiteral("AAAA0000000000000000000000000001")
                && p.vendor == QStringLiteral("Waves") && p.format == Format::Vst3
                && p.path.endsWith(QStringLiteral("Top.vst3"));
        } else if (p.name == QStringLiteral("H-EQ Stereo")) {
            classRowsOk = classRowsOk && p.classUid == QStringLiteral("AAAA0000000000000000000000000002");
        } else {
            fileRowsOk = fileRowsOk && p.classUid.isEmpty() && p.vendor.isEmpty();
        }
    }
    report("expanded rows carry classUid, vendor and the module path", classRowsOk);
    report("unexpanded rows have no classUid", fileRowsOk);
    report("scan cache file is written", QFileInfo::exists(cacheFile));

    describeCalls = 0;
    const QList<PluginInfo> cached = VstPluginScanner::scan({root}, describer, cacheFile);
    QStringList cachedNames;
    for (const PluginInfo& p : cached) {
        cachedNames << p.name;
    }
    report("unchanged modules are served from the cache", describeCalls == 0 && cachedNames == expandedNames,
           std::to_string(describeCalls));

    touch(root + QStringLiteral("/Top.vst3"), "changed-bytes");   // new size => re-described
    describeCalls = 0;
    describedPaths.clear();
    VstPluginScanner::scan({root}, describer, cacheFile);
    report("a changed module is described again",
           describeCalls == 1 && describedPaths == QStringList{QStringLiteral("Top.vst3")},
           describedPaths.join(',').toStdString());
    report("formatName/parseFormat round-trip", parseFormat(formatName(Format::Vst2)) == Format::Vst2
           && parseFormat(QStringLiteral("VST3")) == Format::Vst3
           && parseFormat(QString()) == Format::Vst3);
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("AetherSDR"));
    QCoreApplication::setApplicationName(QStringLiteral("AetherSDR"));

    testDryPaths();
    testMissingPlugin();
    testOrderAndBypass();
    testBypassedEntriesLoadLazily();
    testFaultFailsOpen();
    testWetMixAndSanitise();
    testWetMixAlignsDryToWet();
    testSlicing();
    testJsonAndState();
    testRestoreOrderKeepsSecondChain();
    testAsyncStageProcessesThroughWorker();
    testAsyncStageStarvationLatches();
    testAsyncStageReprimeDoesNotLatch();
    testChainAsyncForX86();
    testChainSyncForX64();
    testScanner();

    std::printf("\n%s\n", g_failed == 0 ? "ALL PASSED" : "SOME TESTS FAILED");
    return g_failed == 0 ? 0 : 1;
}
