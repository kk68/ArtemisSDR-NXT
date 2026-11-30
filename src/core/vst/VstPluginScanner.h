#pragma once

#include "core/vst/VstTypes.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace AetherSDR::vst {

// Discovery of installed plug-ins. The directory walk is extension based
// (ported from ArtemisSDR-Next's CollectVstPlugins / CollectVstPluginsSubdirs);
// on top of that, every VST3 module found is opened through a
// ModuleDescriber so a shell module expands into the plug-ins it actually
// carries. Waves' WaveShell is the canonical case: one file, dozens of
// plug-ins, and without the expansion the operator sees only the shell's
// file name (KK68, 2026-09-24). VST2 .dll files are never opened here; a
// listed .dll is only *probably* a plug-in and the chain finds out for real
// when it loads the entry.
class VstPluginScanner {
public:
    // Walk each root: `*.vst3` files and directories whose name ends in
    // `.vst3` (a bundle directory terminates its branch — its Contents tree
    // is the plug-in, not a folder of plug-ins) are VST3; `*.dll` files are
    // VST2. Recurses three directory levels below each root because vendor
    // installs nest freely (Vendor\VST\Win32\Plugin.dll). Paths are
    // de-duplicated case-insensitively and the result is sorted by name.
    // An unreadable or missing root contributes nothing.
    //
    // With a `describer`, each VST3 module is described and replaced by one
    // PluginInfo per exported audio-effect class (name and vendor from the
    // module's factory, classUid set). A module the describer cannot read
    // keeps its file-name row with an empty classUid, so nothing that the
    // plain walk would list ever disappears. Without a describer the walk
    // alone is returned.
    //
    // `cacheFile`, when given, is a JSON file remembering each described
    // module's classes keyed by path, size and modification time; a module
    // that has not changed is not opened again. The file is rewritten after
    // every scan with only the modules seen, so removed plug-ins fall out.
    static QList<PluginInfo> scan(const QStringList& roots,
                                  const ModuleDescriber& describer = {},
                                  const QString& cacheFile = {});

    // The conventional Windows install locations.
    static QStringList defaultRoots();

    // Reads the PE machine word of a plug-in binary. For a `.vst3` bundle
    // directory, looks for Contents/x86_64-win/*.vst3 (X64) or
    // Contents/x86-win/*.vst3 (X86). Anything unreadable is Unknown.
    static Bitness probeBitness(const QString& path);

    // Directory-level recursion budget below each root (see scan()).
    static constexpr int kMaxDepth = 3;
};

} // namespace AetherSDR::vst
