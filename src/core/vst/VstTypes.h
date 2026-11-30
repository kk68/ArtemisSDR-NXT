#pragma once

#include <QList>
#include <QString>

#include <functional>

// Plain value types shared by the VST hosting layer (src/core/vst/). Qt Core
// only — nothing in this directory may pull QtWidgets (engine boundary EB2).
namespace AetherSDR::vst {

// Plug-in binary format. VST3 plug-ins are `.vst3` files or bundle
// directories; VST2 plug-ins are plain `.dll` effects hosted through the
// bridge's clean-room VST2 shim.
enum class Format {
    Vst2,
    Vst3,
};

// CPU architecture of a plug-in binary, read from the PE machine word. A
// 32-bit plug-in in a 64-bit host is bridged out-of-process by the native
// bridge, so the scanner surfaces this for the operator to see.
enum class Bitness {
    Unknown,
    X86,
    X64,
};

// One discoverable plug-in as reported by VstPluginScanner. A VST3 module
// may export several audio-effect classes (Waves' WaveShell carries every
// installed Waves plug-in in one file); such a module yields one PluginInfo
// per class, all sharing `path` and told apart by `classUid`. An empty
// classUid means "the module's first audio-effect class", which is what a
// single-plug-in module and every VST2 .dll gets.
struct PluginInfo {
    QString path;
    Format  format{Format::Vst3};
    QString name;
    Bitness bitness{Bitness::Unknown};
    QString classUid;   // VST3 class ID (32 hex chars) or empty
    QString vendor;     // as the module's factory reports it, may be empty
};

// One audio-effect class a VST3 module exports, as the bridge's
// acvst_describe reports it.
struct ModuleClassInfo {
    QString uid;
    QString name;
    QString category;   // VST3 sub-categories, e.g. "Fx|Restoration"
    QString vendor;
};

// Opens a VST3 module, lists its audio-effect classes and unloads it. An
// empty list means the module could not be read or exports no effect.
// Runs on whatever thread the scanner runs on. The production describer is
// bridgeModuleDescriber() (BridgeRuntime.h); tests inject fakes.
using ModuleDescriber = std::function<QList<ModuleClassInfo>(const QString& path)>;

// Live state of one chain entry as shown to the operator.
//   Off       — entry disabled, or no sample rate known yet (never loaded)
//   Loading   — a background load is queued or in flight
//   Ready     — runtime loaded and processing
//   Fault     — load failed or the runtime failed a process() call; the
//               entry is skipped (fail-open) until it is reloaded
//   Bypassed  — runtime loaded but the entry is bypassed by the operator
enum class EntryStatus {
    Off,
    Loading,
    Ready,
    Fault,
    Bypassed,
};

inline QString formatName(Format format)
{
    return format == Format::Vst2 ? QStringLiteral("vst2") : QStringLiteral("vst3");
}

// Case-insensitive parse of formatName() output (also accepts "VST3"/"VST2").
// Unknown strings default to Vst3, the more common format.
inline Format parseFormat(const QString& text)
{
    return text.compare(QStringLiteral("vst2"), Qt::CaseInsensitive) == 0
        ? Format::Vst2
        : Format::Vst3;
}

inline QString entryStatusName(EntryStatus status)
{
    switch (status) {
    case EntryStatus::Off:      return QStringLiteral("Off");
    case EntryStatus::Loading:  return QStringLiteral("Loading");
    case EntryStatus::Ready:    return QStringLiteral("Ready");
    case EntryStatus::Fault:    return QStringLiteral("Fault");
    case EntryStatus::Bypassed: return QStringLiteral("Bypassed");
    }
    return QStringLiteral("Off");
}

} // namespace AetherSDR::vst
