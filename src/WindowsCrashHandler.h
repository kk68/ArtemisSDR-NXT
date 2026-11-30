#pragma once

#include <QString>

namespace AetherSDR {

// Last-chance diagnostics for a Windows crash (Principle VIII: a fault that
// leaves no evidence cannot be fixed).
//
// An unhandled SEH exception (access violation, stack overflow, an uncaught
// C++ exception reaching the runtime, abort()) ends the process with nothing
// on disk: the async log writer flushes every 250 ms, so the lines that
// matter most are the ones lost, and Windows keeps only an Event Viewer
// entry unless WER LocalDumps was configured by hand. This installs an
// unhandled-exception filter that, in the crashing thread and with no heap
// use it can avoid, writes a minidump beside the logs and appends one line
// to the active log file synchronously: exception code, faulting address,
// the module it lies in and the offset into it, which is enough to map to a
// source line against the matching build.
//
// No-op on other platforms.
void installWindowsCrashHandler(const QString& logDirectory,
                                const QString& activeLogPath,
                                const QString& applicationVersion);

} // namespace AetherSDR
