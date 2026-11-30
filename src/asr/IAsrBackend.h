#pragma once

#include <QString>

#include <vector>

// Backend-agnostic ASR inference interface (RFC #4333). AsrEngine drives this
// on its worker thread and never depends on a concrete engine. WhisperAsrBackend
// is the production implementor; tests inject a deterministic fake so the
// engine's threading/segmentation logic can be verified without a model.
//
// All calls happen on the worker thread; implementations need not be
// thread-safe.

namespace AetherSDR {

// One transcription result: the recognized text plus a confidence in [0, 1]
// (1 = most confident). Confidence drives the panel's color-coding, mirroring
// the CW decoder's cost-based coloring.
struct AsrTranscript {
    QString text;
    float confidence = 0.0f;
    // The decoder's own estimate that the audio held no speech at all, in
    // [0, 1] (whisper: the <|nospeech|> token's probability at the first
    // decode step). 0 when the backend has no such estimate. The engine uses
    // it to keep a live decode of static off the screen.
    float noSpeechProb = 0.0f;
    // Language the decode ran in (ISO 639-1, e.g. "en"), when the backend
    // detected or was told one; empty when unknown. Diagnostic: a misdetected
    // language on a noisy over is a classic way to get a garbage decode.
    QString language;
};

class IAsrBackend {
public:
    virtual ~IAsrBackend() = default;

    // Load a model from disk. Returns false and sets *error (if non-null) on
    // failure. May be called again to switch models.
    virtual bool load(const QString& modelPath, QString* error) = 0;

    virtual bool isLoaded() const = 0;

    // Transcribe one utterance of 16 kHz mono float samples in [-1, 1]. Returns
    // the recognized text + confidence (text empty for non-speech). Sets *error
    // on failure.
    virtual AsrTranscript transcribe(const std::vector<float>& pcm16k, QString* error) = 0;

    // Provisional decode of an utterance that is STILL OPEN (the segmenter has
    // not closed it yet), so the panel can show live text before the final
    // decode. Same input contract as transcribe(), but it must leave every piece
    // of state a later final decode depends on untouched (carried context, …).
    // Opt-in per backend: only a backend cheap enough to decode the growing
    // utterance every second or so returns true from supportsProvisional(); the
    // engine never calls transcribeProvisional() otherwise (a remote HTTP
    // round-trip per step would be a waste, not a feature).
    virtual bool supportsProvisional() const { return false; }
    virtual AsrTranscript transcribeProvisional(const std::vector<float>& pcm16k, QString* error)
    {
        return transcribe(pcm16k, error);
    }

    // Release the loaded model. Called before destruction; idempotent.
    virtual void unload() = 0;

    // Opt-in: when true, condition each decode on the text the backend
    // itself produced on its last confident segment, for continuity across
    // segment boundaries. The whisper backend does this by passing the carried
    // text as an explicit decode prompt (not by reusing whisper's own internal
    // prompt state), so the confidence gate and resetContext() fully control what
    // conditions the next decode. Default is off (independent decodes) — the
    // historical behavior. No-op for backends that don't support it.
    virtual void setContextCarryEnabled(bool) {}

    // Drop any carried context so the next decode starts clean.
    // The engine calls this on a long silence gap and on an explicit Clear, so a
    // noisy/garbled prior can't keep conditioning later utterances. No-op for
    // backends that don't carry context.
    virtual void resetContext() {}
};

} // namespace AetherSDR
