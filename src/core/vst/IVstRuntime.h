#pragma once

#include "core/vst/VstTypes.h"

#include <QString>

#include <functional>
#include <memory>

namespace AetherSDR::vst {

// One loaded plug-in instance. The production implementation wraps the
// native `acvst_*` bridge (BridgeRuntime); tests inject fakes through
// RuntimeFactory.
//
// Threading: process() is called from the audio thread and must be
// real-time safe (no allocation, no blocking beyond what the plug-in itself
// does). Every other method is called from the chain's own (GUI) thread.
// Destruction happens on the GUI thread, never on the audio thread.
class IVstRuntime {
public:
    virtual ~IVstRuntime() = default;

    // Process one block of interleaved stereo audio. `in` and `out` each
    // hold frames*2 floats and never alias. `frames` is at most the maxBlock
    // the instance was created with. Returns false on a plug-in fault; the
    // chain then drops the entry out of the block (fail-open) and leaves the
    // rest of the chain running.
    virtual bool process(const float* in, float* out, int frames) noexcept = 0;

    // Plug-in reported latency in samples at the current sample rate.
    virtual int latencySamples() const noexcept = 0;

    // Native editor window. `ownerHandle` is a platform window handle (HWND
    // on Windows) so the editor stays above the host window; nullptr opens
    // it unowned.
    virtual bool openEditor(const QString& title, void* ownerHandle) = 0;
    virtual void closeEditor() = 0;
    virtual bool isEditorOpen() const = 0;

    // Persist / restore the plug-in's component + controller state. The
    // bridge remembers the last path handed to loadState() and auto-saves
    // there on editor close and unload, so the chain always routes the
    // per-entry state path through loadState() even before a file exists.
    virtual bool saveState(const QString& file) = 0;
    virtual bool loadState(const QString& file) = 0;

    // How long the bridge waits for a late out-of-process (bridged 32-bit)
    // reply before passing the block dry. The TX chain asks for a deeper
    // grace than RX because its worker rides a deeper ring.
    virtual void setProcessGraceMs(int ms) = 0;
};

// Creates a runtime for `info` at `sampleRate` / `maxBlock`. Returns nullptr
// and fills `error` (never null) when the plug-in cannot be loaded. Runs on
// the chain's background load thread, so it may block for as long as the
// plug-in takes to initialise.
using RuntimeFactory = std::function<std::unique_ptr<IVstRuntime>(
    const PluginInfo& info, int sampleRate, int maxBlock, QString* error)>;

} // namespace AetherSDR::vst
