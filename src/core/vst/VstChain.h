#pragma once

#include "core/vst/IVstRuntime.h"
#include "core/vst/VstAsyncStage.h"
#include "core/vst/VstLog.h"
#include "core/vst/VstTypes.h"

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace AetherSDR::vst {

// An ordered chain of VST plug-ins inserted into one audio path. One
// instance per scope ("rx", "tx"). Modelled on ArtemisSDR-Next's
// RxVstChainInsertSink: every entry fails open (a disabled, bypassed,
// loading or faulted entry is skipped, never silencing audio), and the wet
// mix applies at the chain output against a copy of the chain's dry input
// delayed by the summed reported latency of the stages that processed the
// block. VST3/VST2 plug-ins that report latency emit their audio for source
// sample T at buffer position T+L, so an undelayed dry copy plays the raw
// signal L samples ahead of its own processed version — below 100% Wet the
// operator hears it as a pre-echo of the chain output ("I hear both", ANAN
// bench 2026-11-16). Delaying the dry by L makes the blend a true
// time-aligned parallel mix, the DAW convention.
//
// Defaults differ from Artemis on purpose: the chain starts with
// enabled=false and bypassed=false, so a freshly created chain is dry until
// the operator switches it on, and switching it on does not also require
// un-bypassing it.
//
// ---------------------------------------------------------------------
// Threading contract
// ---------------------------------------------------------------------
// * The audio thread calls only prepare(), process() and reset().
//   process() loads one immutable Snapshot (std::atomic<std::shared_ptr>)
//   once per call and holds it for the call. It never takes a mutex the
//   GUI thread can hold for long; the only lock is the atomic shared_ptr's
//   internal spinlock, held for nanoseconds by either side.
// * Masters (enabled, bypassed, wetMix) are std::atomic.
// * All topology and lifecycle work (add/remove/move, editors, JSON) runs
//   on the thread that owns this QObject (the GUI thread). Each change
//   builds a fresh Snapshot and swaps it in; the previous Snapshot stays
//   alive until the audio thread has dropped its reference, at which point
//   it is released on the GUI thread — so a runtime is only ever destroyed
//   on the GUI thread, after the audio thread can no longer reach it.
// * Loads run on one background std::jthread per chain, fed by a queue of
//   jobs. A finished load is published to the chain's thread through
//   QMetaObject::invokeMethod, which adopts (or discards, if the entry was
//   removed or re-prepared meanwhile) the runtime and swaps a new Snapshot.
// * Per-entry lastBlockMs is measured with std::chrono on the audio thread
//   and stored in an atomic; a process() fault is flagged in an atomic and
//   forwarded to the GUI thread with one queued call (the only allocation
//   process() can ever make, and only on that exceptional transition).
//   A block slower than 5 ms is logged on lcVst, rate-limited to one line
//   per 200 ms.
// * Async mode. When the published Snapshot contains an entry whose
//   PluginInfo.bitness is X86 (bridged out-of-process, reply time not under
//   the audio thread's control) the Snapshot carries async=true and
//   process() only moves samples through a VstAsyncStage: the stage's own
//   worker thread runs the very same processBlock() over the same Snapshot
//   in kChunkFrames chunks, with its own scratch pair, so a sync<->async
//   topology flip can never race the audio thread's buffers. The stage is
//   created lazily on the chain thread before the first async Snapshot is
//   published and lives until the chain is destroyed; every topology
//   publish re-primes it instead of emptying it. Chains without an X86
//   entry never start the worker and process synchronously exactly as
//   above. latencySamples() then adds the stage's pipeline latency.
// * The plug-in state file is auto-saved on closeEditor() and before a
//   runtime is unloaded.
// * The owner must stop calling process() before destroying the chain.
class VstChain : public QObject {
    Q_OBJECT

public:
    // Largest block handed to a runtime; longer blocks are sliced.
    static constexpr int kMaxBlock = 4096;
    static constexpr int kChannels = 2;

    struct Entry {
        QString     path;
        Format      format{Format::Vst3};
        QString     name;
        QString     classUid;   // VST3 class inside a multi-plug-in module, or empty
        bool        enabled{true};
        bool        bypassed{false};
        EntryStatus status{EntryStatus::Off};
        QString     fault;
        int         latencySamples{0};
        double      lastBlockMs{0.0};
    };

    explicit VstChain(QString scope, RuntimeFactory factory, QObject* parent = nullptr);
    ~VstChain() override;

    VstChain(const VstChain&)            = delete;
    VstChain& operator=(const VstChain&) = delete;

    // ---- audio thread ------------------------------------------------
    void prepare(double sampleRate);
    void process(float* interleaved, int frames, int channels) noexcept;
    void reset() noexcept;

    // ---- masters (any thread) ----------------------------------------
    bool  isEnabled() const noexcept { return m_enabled.load(std::memory_order_relaxed); }
    void  setEnabled(bool enabled);
    bool  isBypassed() const noexcept { return m_bypassed.load(std::memory_order_relaxed); }
    void  setBypassed(bool bypassed);
    float wetMix() const noexcept { return m_wetMix.load(std::memory_order_relaxed); }
    void  setWetMix(float mix);

    // ---- topology (chain thread) --------------------------------------
    QString scope() const { return m_scope; }
    double  sampleRate() const noexcept { return m_sampleRate.load(std::memory_order_relaxed); }

    QList<Entry> entries() const;
    int  addEntry(const PluginInfo& info);
    void removeEntry(int index);
    void moveEntry(int from, int to);
    void setEntryEnabled(int index, bool enabled);
    void setEntryBypassed(int index, bool bypassed);

    bool openEditor(int index, void* ownerHandle);
    void closeEditor(int index);
    bool isEditorOpen(int index) const;

    // Sum of the latencies of the entries currently in the processing path,
    // plus VstAsyncStage::kPipelineLatencyFrames while the chain is async.
    int latencySamples() const;

    // True while the published snapshot routes through the async stage
    // (at least one X86 entry is in the processing path). Any thread.
    bool isAsync() const noexcept;
    // True when the async stage has latched to its time-aligned dry ring
    // for the current feed (diagnostics / tests). Chain thread.
    bool isAsyncDryLatched() const;

    QJsonObject toJson() const;
    void fromJson(const QJsonObject& json);

    // <AppLocalData>/vst-state/<scope>/<stem>-<sha256[0:8] of lowercased path>.vststate
    // An entry with a classUid hashes "<path>#<uid>" and uses the plug-in's
    // name as the stem, so two plug-ins out of one shell module never share
    // a state file.
    QString statePathFor(const PluginInfo& info) const;
    QString statePathFor(const QString& pluginPath) const;

signals:
    void entriesChanged();
    void entryStatusChanged(int index);
    void mastersChanged();

private:
    // Audio-thread view of one entry, shared with the GUI-side slot.
    struct Live {
        quint64             id{0};
        QString             name;   // immutable after construction; read by the slow-block log
        std::atomic<double> lastBlockMs{0.0};
        std::atomic<int>    latency{0};
        std::atomic<bool>   fault{false};
    };

    struct Stage {
        std::shared_ptr<IVstRuntime> runtime;
        std::shared_ptr<Live>        live;
    };

    struct Snapshot {
        std::vector<Stage> stages;
        bool               async{false};   // any stage is a bridged X86 entry
    };

    // Latency-aligned dry history for the wet mix: the frames fed to
    // processBlock, ring-buffered and read back L frames behind, where L is
    // the summed reported latency of the stages that produced the block.
    // Cursors count processed frames, not wall clock, so the blend stays
    // aligned across the async stage's drops; a gap of more than
    // kDryAlignStaleNs between calls restarts the timeline (a long TX bypass
    // or master-off must not mix in seconds-old audio). One context per
    // hosting mode: the snapshot's async flag selects which thread touches
    // which, so the audio thread and the async worker never share one.
    struct DryDelay {
        std::vector<float> ring;          // kDryAlignCapFrames frames, stereo
        qint64             writeFrame{0}; // absolute processed-frame cursor
        qint64             lastCallNs{0};
    };

    static void resetDryDelay(DryDelay& delay) noexcept;

    struct Slot {
        quint64                      id{0};
        PluginInfo                   info;
        bool                         enabled{true};
        bool                         bypassed{false};
        bool                         loading{false};
        bool                         editorPending{false};   // open once loaded
        void*                        editorOwner{nullptr};
        QString                      fault;
        std::shared_ptr<IVstRuntime> runtime;
        std::shared_ptr<Live>        live;
    };

    struct LoadJob {
        quint64    id{0};
        PluginInfo info;
        int        sampleRate{0};
        QString    statePath;
    };

    int  indexOf(quint64 id) const;
    EntryStatus statusOf(const Slot& slot) const;
    void publishSnapshot();
    void retireRuntime(std::shared_ptr<IVstRuntime> runtime, const QString& statePath);
    void reapRetired();
    void queueLoad(Slot& slot, bool evenIfBypassed = false);
    void reloadAll(bool rateChanged);
    void onLoadFinished(quint64 id, int sampleRate,
                        std::shared_ptr<IVstRuntime> runtime, const QString& error);
    void onProcessFault(quint64 id);
    void loadWorker(std::stop_token stop);
    void processBlock(const Snapshot& snapshot, float* block, int frames, float wetMix,
                      float* bufA, float* bufB) noexcept;
    void asyncChunk(float* chunk, int frames) noexcept;   // VstAsyncStage worker thread

    const QString  m_scope;
    RuntimeFactory m_factory;

    std::atomic<bool>   m_enabled{false};
    std::atomic<bool>   m_bypassed{false};
    std::atomic<float>  m_wetMix{1.0f};
    std::atomic<double> m_sampleRate{0.0};

    std::atomic<std::shared_ptr<const Snapshot>> m_snapshot;

    std::vector<Slot> m_slots;
    quint64           m_nextId{1};

    // Preallocated ping-pong pair for the audio thread (kMaxBlock frames,
    // stereo). Sized once in the constructor; never touched by the GUI.
    std::vector<float> m_bufA;
    std::vector<float> m_bufB;
    // The same pair for the async stage's worker thread.
    std::vector<float> m_workerBufA;
    std::vector<float> m_workerBufB;
    // The dry-history pair: m_drySync belongs to whichever thread hosts a
    // synchronous snapshot, m_dryAsync to the async stage's worker. Sized
    // once in the constructor like the scratch buffers.
    static constexpr int kDryAlignCapFrames = 16384;   // ~341 ms at 48 kHz
    static constexpr int kDryAlignMaxLatencyFrames = kDryAlignCapFrames - kMaxBlock;
    DryDelay m_drySync;
    DryDelay m_dryAsync;
    std::atomic<qint64> m_lastSlowLogNs{0};

    // Old snapshots the audio thread had not released within the bounded
    // wait in publishSnapshot(); reaped on the next publish.
    std::vector<std::shared_ptr<const Snapshot>> m_retired;

    std::mutex                  m_jobMutex;
    std::condition_variable_any m_jobCv;   // _any: waits on a std::stop_token
    std::deque<LoadJob>         m_jobs;
    std::jthread                m_loader;  // joined in ~VstChain before members die
    // Created on the chain thread before the first async Snapshot is
    // published; declared after the loader so it is torn down (worker
    // joined) first, before anything asyncChunk() touches goes away.
    std::unique_ptr<VstAsyncStage> m_async;
};

} // namespace AetherSDR::vst
