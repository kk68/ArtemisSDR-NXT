#pragma once

#include "asr/AsrSegmenter.h"
#include "asr/IAsrBackend.h"
#include "asr/SpeakerClusterer.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

class QThread;

namespace AetherSDR {

class Resampler;
class SileroVad;
class SpeakerEmbedder;

// Factory that constructs an ASR backend. Invoked on the worker thread so the
// backend (and any model context) lives entirely there.
using AsrBackendFactory = std::function<std::unique_ptr<IAsrBackend>()>;
// Creates a fully loaded speaker embedder on the ASR worker thread. Production
// uses the default loader; tests may inject a deterministic slow loader to
// prove model preparation never occupies the caller thread.
using AsrSpeakerEmbedderFactory =
    std::function<std::unique_ptr<SpeakerEmbedder>(const QString& modelPath)>;

// Worker half of the ASR engine — runs on a dedicated thread, owns the backend
// and the segmenter, and does all CPU-heavy work (segmentation + inference).
// Never touched directly by callers; AsrEngine marshals to it via queued
// signals. (Declared here so AUTOMOC sees its Q_OBJECT.)
class AsrWorker : public QObject {
    Q_OBJECT
public:
    AsrWorker(AsrBackendFactory factory, AsrSegmenter::Config segConfig,
              AsrSpeakerEmbedderFactory speakerEmbedderFactory);
    ~AsrWorker() override;

    // Thread-safe; call directly (NOT via a queued signal — the whole point is
    // to take effect immediately, ahead of anything already queued). When true,
    // processAudio() becomes a no-op for any call already sitting in the event
    // queue, instead of draining the segmenter/blocking-transcribing through a
    // whole backlog. Used so shutdown and ASR-disable don't have to wait for a
    // backlog of queued segments to finish (each includes a blocking transcribe).
    void setCancelPending(bool cancel) { m_cancelPending.store(cancel, std::memory_order_relaxed); }

    // Thread-safe; set once by ~AsrEngine() before it joins this thread. Distinct
    // from setCancelPending() above, which is ALSO raised on every ASR-disable
    // (i.e. whenever the audio tap goes off) and so cannot mean "shutting down".
    // Stages that would otherwise lengthen the join — backend/VAD creation and
    // the ~24 MB speaker ONNX session — check this before starting (#4737).
    void requestShutdown() { m_shuttingDown.store(true, std::memory_order_relaxed); }

public slots:
    void init();                                   // create backend on this thread
    void loadModel(const QString& modelPath);
    void loadSpeakerModel(const QString& modelPath);
    void setSpeakerLabelingEnabled(bool on);
    // Mono float samples at sampleRate; resampled to whisper's 16 kHz on this
    // (worker) thread before segmentation — never on the audio/caller thread.
    void processAudio(const QVector<float>& monoSamples, int sampleRate);
    void setMaxSegmentMs(int ms);
    void setSpeechRms(float rms);
    void setHangoverMs(int ms);
    void setOverlapMs(int ms);
    void setSpeakerThreshold(float t);
    // Opt-in (RFC #4818), see IAsrBackend::setContextCarryEnabled.
    void setContextCarryEnabled(bool on);
    void clearContext();   // flush carried context (long gap / Clear button)
    void reset();

signals:
    void receiveActivity(bool speaking);
    void loaded();
    void loadFailed(const QString& error);
    void speakerModelLoaded(const QString& modelPath, bool loaded);
    // speaker: 0-based cluster index (A/B/C…), or -1 when labeling is off.
    void segmentText(const QString& text, float confidence, int speaker);
    // Live text for the utterance still being spoken (see
    // maybeDecodeProvisional()). Replaces the previous provisional text; an
    // empty string withdraws it (the utterance closed — its segmentText follows
    // — or was discarded).
    // speaker: the live utterance's speaker label (see maybeDecodeProvisional),
    // -1 when labeling is off or undecided.
    void provisionalText(const QString& text, float confidence, int speaker);
    void processedMs(double ms); // this chunk fully handled (for the backlog meter)
    void errorOccurred(const QString& error);

private:
    // Resample arbitrary-rate mono to 16 kHz mono (returns the input unchanged
    // when already 16 kHz). Builds/rebuilds the r8brain resampler on rate change.
    std::vector<float> toSixteenK(const QVector<float>& monoSamples, int sampleRate);

    // Decode one closed utterance and emit its final text (with the live-text
    // fallbacks and merge). `hadProvisional`/`held*` describe the live text
    // that was on screen for it, if any.
    void finalizeSegment(const AsrSegmenter::ClosedSegment& seg, bool hadProvisional,
                         const QString& heldProvisional, float heldProvisionalConfidence,
                         int heldProvisionalAudioMs);
    // Speaker label for a closed utterance (A=0, B=1, …; -1 = none), applying
    // the continuation prior and the minimum length for founding a speaker.
    int attributeSpeaker(const AsrSegmenter::ClosedSegment& seg);
    // Speaker-change detection on the open utterance: compares the voice in
    // its last few seconds with its start and splits it when the voice has
    // changed, so each speaker gets their own final. Called after every feed.
    void maybeSplitOnSpeakerChange();
    // Provisional (live) decode of the still-open utterance, when the backend
    // supports it and the pacing rules allow one now. Called after every feed.
    void maybeDecodeProvisional();
    // Withdraw any provisional text on screen and restart the pacing state.
    void clearProvisional();

    AsrBackendFactory m_factory;
    AsrSpeakerEmbedderFactory m_speakerEmbedderFactory;
    std::unique_ptr<IAsrBackend> m_backend;
    AsrSegmenter m_segmenter;
    std::unique_ptr<SileroVad> m_vad;   // built in init() when a model path is set
    std::string m_vadModelPath;         // optional Silero VAD .onnx (empty = energy)
    std::unique_ptr<SpeakerEmbedder> m_embedder; // built by loadSpeakerModel()
    SpeakerClusterer m_clusterer;       // online A/B/C… labeling
    std::string m_speakerModelPath;     // path m_embedder was built from ("" = none)
    bool m_speakerLabelingEnabled = false; // operator intent; embedder presence gates
    QString m_prevSegmentText;          // last decode's text — tail source for overlap de-dup (#4821)
    std::unique_ptr<Resampler> m_resampler;
    int m_resamplerSrcRate = 0;
    bool m_warnedNoModel = false;
    // Provisional-decode pacing (see maybeDecodeProvisional()).
    QElapsedTimer m_provisionalClock;          // wall clock since the last provisional decode
    bool m_provisionalClockValid = false;      // false until the first decode of an utterance
    int m_provisionalIntervalMs = 1000;        // adaptive: grows when decodes are slow
    std::size_t m_provisionalDecodedSamples = 0; // open-segment length at the last decode
    bool m_provisionalShown = false;           // provisional text is on screen
    QString m_lastProvisionalText;             // what is on screen (kept if the final yields nothing)
    float m_lastProvisionalConfidence = 0.0f;
    int m_lastProvisionalSpeaker = -1;
    int m_lastProvisionalAudioMs = 0;          // audio the shown live text was decoded from
    int m_openSegmentSpeaker = -1;             // live label for the open utterance (-1 = undecided)
    int m_prevSegmentSpeaker = -1;             // speaker of the last labelled final (continuation prior)
    // Speaker-change detection state for the open utterance (see
    // maybeSplitOnSpeakerChange()).
    std::vector<float> m_openSegmentRefEmbedding; // voice at the start of the open utterance
    std::size_t m_speakerCheckSamples = 0;     // open-segment length at the last check
    std::size_t m_pendingSplitIndex = 0;       // where the candidate change began
    int m_pendingSplitCount = 0;               // consecutive checks that saw the change
    std::atomic<bool> m_cancelPending{false}; // see setCancelPending()
    std::atomic<bool> m_shuttingDown{false};  // see requestShutdown()
};

// Engine half — main-thread facing. Accepts 16 kHz mono audio, ships it to the
// worker, and re-emits transcription results. Threading obeys the project rule:
// worker communicates only via auto-queued signals; no shared mutable state,
// no work on the audio callback (pushAudio only copies + posts).
class AsrEngine : public QObject {
    Q_OBJECT
public:
    // The only constructor: inject the backend factory. Production code passes
    // whisperAsrBackendFactory(); tests pass a deterministic fake.
    explicit AsrEngine(AsrBackendFactory factory, QObject* parent = nullptr);
    AsrEngine(AsrBackendFactory factory, const AsrSegmenter::Config& segConfig,
              QObject* parent = nullptr,
              AsrSpeakerEmbedderFactory speakerEmbedderFactory = {});
    ~AsrEngine() override;

    // Disabling drops any already-queued backlog (see AsrWorker::setCancelPending)
    // rather than letting the worker keep transcribing it after the UI already
    // says "Disabled". Re-enabling clears the cancel flag so work resumes.
    void setEnabled(bool on);
    bool isEnabled() const { return m_enabled; }

    // Load/switch the model file (async; emits ready() or loadFailed()).
    void setModelPath(const QString& modelPath);
    QString modelPath() const { return m_modelPath; }
    bool isReady() const { return m_ready; }

    // Speaker labeling is independent from the ASR backend. Loading is queued
    // onto the worker so UI toggles never tear down a busy inference thread.
    void setSpeakerModelPath(const QString& modelPath);
    void setSpeakerLabelingEnabled(bool on);
    // Pure operator intent: only setSpeakerLabelingEnabled() writes it, so it
    // stays true after a failed load. Whether labels are actually produced is
    // gated by the worker holding an embedder, which a failed load drops.
    bool isSpeakerLabelingEnabled() const { return m_speakerLabelingEnabled; }

    // Feed mono audio at its native sampleRate (e.g. the 24 kHz RX pipeline).
    // Ignored unless enabled. Cheap — copies and posts to the worker, which
    // resamples to 16 kHz. No work happens on the caller/audio thread.
    void pushAudio(const QVector<float>& monoSamples, int sampleRate);

    // Segmentation tuning (applied on the worker thread):
    //  - decode buffer: max audio (ms) before a decode is forced without silence
    //  - speech RMS: VAD energy threshold (lower = more sensitive)
    //  - silence duration: trailing silence (ms) that closes an utterance
    void setDecodeBufferMs(int ms);
    void setSpeechRms(float rms);
    void setSilenceDurationMs(int ms);
    //  - overlap: boundary-word recovery window (ms) carried across a cap-forced
    //    segment close so a word split at the cut isn't lost (RFC #4821). 0 = off.
    void setOverlapMs(int ms);
    //  - speaker threshold: cosine match threshold for A/B/C clustering (0..1)
    void setSpeakerThreshold(float threshold);

    // Opt-in (RFC #4818), applied live, no engine rebuild:
    //  - context carry: condition each decode on the backend's own previous
    //    confident output, for continuity across segment boundaries (off =
    //    independent decodes, the historical default)
    void setContextCarryEnabled(bool on);
    // Flush any carried decode context (Copy Assist Clear button); the display
    // and the context reset together for a clean fresh start.
    void clearContext();

    void reset();

signals:
    void receiveActivity(bool speaking);
    void resetFinished();
    void ready();
    void loadFailed(const QString& error);
    void speakerModelLoaded(const QString& modelPath, bool loaded);
    // speaker: 0-based speaker index (A/B/C…), or -1 when labeling is off.
    void finalText(const QString& text, float confidence, int speaker);
    // Live text for the utterance still being spoken, re-decoded about once a
    // second on backends that support it (whisper). Each emission REPLACES the
    // previous provisional text; an empty text withdraws it. The utterance's
    // finalText always follows (after an empty provisionalText), so a consumer
    // that ignores this signal sees exactly the historical behaviour.
    // speaker: 0-based index as for finalText, or -1 when labeling is off or
    // the live utterance is not yet attributable.
    void provisionalText(const QString& text, float confidence, int speaker);
    // Transcription backlog: seconds of received audio not yet handled by the
    // worker (grows when it can't keep up with real time).
    void backlogChanged(double seconds);
    void error(const QString& error);

    // Internal: engine -> worker (queued). Not part of the public contract.
    void requestLoad(const QString& modelPath);
    void requestLoadSpeakerModel(const QString& modelPath);
    void requestSetSpeakerLabelingEnabled(bool on);
    void requestProcess(const QVector<float>& monoSamples, int sampleRate);
    void requestSetMaxSegmentMs(int ms);
    void requestSetSpeechRms(float rms);
    void requestSetHangoverMs(int ms);
    void requestSetOverlapMs(int ms);
    void requestSetSpeakerThreshold(float threshold);
    void requestSetContextCarryEnabled(bool on);
    void requestClearContext();
    void requestReset();

private:
    void startThread(AsrBackendFactory factory, const AsrSegmenter::Config& segConfig,
                     AsrSpeakerEmbedderFactory speakerEmbedderFactory);

    void updateBacklog(); // recompute lag = pushed − processed, emit if it moved

    QThread* m_thread = nullptr;
    AsrWorker* m_worker = nullptr;
    bool m_enabled = false;
    bool m_ready = false;
    quint64 m_resetGeneration = 0;
    bool m_resetPending = false;
    QString m_modelPath;
    bool m_speakerLabelingEnabled = false;
    double m_pushedMs = 0.0;         // audio handed to the engine (main thread)
    double m_processedMs = 0.0;      // audio the worker reports as handled
    double m_lastBacklogTenths = -1; // last emitted backlog (0.1 s units) — dedup
};

} // namespace AetherSDR
