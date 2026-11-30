#pragma once

#include "core/vst/IVstRuntime.h"
#include "core/vst/VstTypes.h"

#include <QString>

#include <memory>

namespace AetherSDR::vst {

// The production IVstRuntime backed by the native `acvst_*` bridge
// (third_party/aether-vst-bridge/clear_vst3_bridge.h). Compiled in only
// when HAVE_VST is defined; otherwise createBridgeRuntime() returns nullptr
// with an explanatory error so the chain reports a Fault instead of
// silently doing nothing.
//
// The bridge is initialised once per process (acvst_init(ACVST_ABI)) on
// first use, with its diagnostics log routed to
// <AppLocalData>/vst-bridge.log.

// Factory entry point matching RuntimeFactory.
std::unique_ptr<IVstRuntime> createBridgeRuntime(const PluginInfo& info,
                                                 int sampleRate,
                                                 int maxBlock,
                                                 QString* error);

// Convenience: a RuntimeFactory bound to createBridgeRuntime().
RuntimeFactory bridgeRuntimeFactory();

// True when this binary was built with the bridge (HAVE_VST).
bool bridgeAvailable() noexcept;

// A ModuleDescriber over the bridge's acvst_describe: opens a VST3 module,
// lists its audio-effect classes, unloads it. Without HAVE_VST returns an
// empty function, so the scanner falls back to the plain directory walk.
ModuleDescriber bridgeModuleDescriber();

// Where the scanner keeps its describe cache: <dataRoot>/vst-scan-cache.json.
QString scanCachePath();

// Human-readable name for an acvst_status_t value.
QString bridgeStatusName(int status);

} // namespace AetherSDR::vst
