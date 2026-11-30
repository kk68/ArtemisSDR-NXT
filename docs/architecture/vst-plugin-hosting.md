# VST plug-in hosting

How ArtemisSDR-NXT hosts VST2/VST3 effect plug-ins in the client audio paths.
Code: `src/core/vst/` (engine, Qt Core only) over the vendored native
bridge in `third_party/aether-vst-bridge/` (see its `README.md` for the C
API, licences and the helper build). Windows-only in this phase.

This document is factual and is expected to grow; keep sections short and
tied to the code they describe.

## Where the inserts sit

There are two chains, one `VstChain` instance per scope:

| Scope | Owner | Position | Rate |
|---|---|---|---|
| `rx` | `AudioEngine::m_vstRx` | In the RX output path, with the other 48 kHz-native stages (after NR4 / NVIDIA AFX, before RX boost). Skipped while the RX chain is bypassed for TX and whenever the output device rate is below 44.1 kHz (the bridge refuses lower rates). Re-`prepare()`d when the device rate changes. | output device rate |
| `tx` | `AudioEngine::m_vstTx`, handed to `TxVoiceProcessor` as `Processors::vst` | One stage (`TxChainStage::Vst`) in the operator-ordered TX CHAIN, run in the same order as EQ / COMP / GATE / DE-ESS / TUBE / ENH / REVERB. | `TxVoiceProcessor::kDspRate` (48 kHz) |

Both inserts are interleaved stereo (`VstChain::kChannels == 2`). The chain
is constructed on the engine's thread without a QObject parent so it is not
moved onto the audio worker; all topology work runs on that (GUI) thread.

## Threading contract

Summarised from `VstChain.h`, which is the authority:

* The audio thread only calls `prepare()`, `process()` and `reset()`.
  `process()` loads one immutable `Snapshot` (an
  `std::atomic<std::shared_ptr<const Snapshot>>`) per call and holds it for
  the call. It never takes a mutex the GUI thread can hold for long.
* Masters (`enabled`, `bypassed`, `wetMix`) are atomics.
* Topology and lifecycle (add/remove/move, editors, JSON) run on the chain's
  thread. Each change builds a fresh `Snapshot` and swaps it in; the previous
  one is released on the chain thread once the audio thread has dropped it,
  so a runtime is only ever destroyed on the GUI thread.
* Plug-in loads run on one background `std::jthread` per chain and are
  published back through `QMetaObject::invokeMethod`.
* Every entry fails open: a disabled, bypassed, loading or faulted entry is
  skipped, never silencing audio. A `process()` fault flips an atomic and
  posts one queued call to the GUI thread (the only allocation `process()`
  can make, on that transition only). Output is sanitised (non-finite -> 0,
  clamped to +-8) and the wet mix is applied at the chain output against a
  copy of the chain's dry input delayed by the summed reported latency of
  the stages that processed the block. A VST3/VST2 plug-in that reports
  latency L emits its audio for source sample T at buffer position T+L, so
  an undelayed dry copy reached the operator as a pre-echo of its own
  processed version below 100% Wet ("I hear both", ANAN bench 2026-11-16);
  delaying the dry by L restores the time-aligned parallel blend the DAW
  convention promises. The delay line is one per hosting context
  (`m_drySync`: audio thread; `m_dryAsync`: async worker; the snapshot's
  async flag picks), counts processed frames rather than wall time so the
  async stage's drop-oldest cuts never misalign the blend, and restarts
  after a >0.5 s gap between calls so a TX bypass or master-off never
  mixes in stale audio. 0% Wet stays transparent and 100% stays pure wet.

## Out-of-process plug-ins

A 32-bit VST2 `.dll` cannot be loaded into the 64-bit process. The bridge
spawns one `artemis-vst2-x86-host.exe` per such entry and proxies the whole
handle contract (load, process, state, editor, parameters) over a
shared-memory protocol (`artemis_vst2_ipc.h`). The helper is resolved next
to the executable that contains the bridge (`AetherSDR.exe`,
`aether-vst-smoke.exe`); if it is missing the load fails with
`ACVST_FILE_NOT_FOUND` and a `vst2-x86: helper missing:` line in the bridge
log. The helper exits when the entry unloads, when the mapping disappears or
when the parent process dies. `rebuild-and-launch.ps1` builds it as a
separate 32-bit CMake tree (`build-windows-vst2-x86/`) pinned to the main
build's MSVC toolset and stages it next to the application; details in
`third_party/aether-vst-bridge/README.md`.

The reply time of a helper is not under the audio thread's control, so a
chain that contains such an entry is never processed synchronously:

* `VstPluginScanner::probeBitness()` reads the PE machine word (`0x014c` =
  x86, `0x8664` = x64). `VstChain::addEntry()` and `fromJson()` fill
  `PluginInfo::bitness` when the caller left it `Unknown`.
* When the published `Snapshot` contains an entry with `Bitness::X86` it
  carries `async = true` and `process()` routes the block through a
  `VstAsyncStage` (`isAsync()` reports this). Chains without an x86 entry
  keep the synchronous path exactly as before and never start the worker.
* `VstAsyncStage` (port of ArtemisSDR-Next's `TxVstChainInsert`) owns a
  worker `std::jthread` and three interleaved-stereo rings (input, output,
  dry; `kRingFrames = 16384`, drop-oldest). The audio thread's `process()`
  only pushes the block into the input ring and pops the same number of wet
  frames from the output ring under one micro-lock, no plug-in code. The
  worker pulls `kChunkFrames = 1024` frames at a time and runs the chain's
  ordinary synchronous pass over the current snapshot on its own scratch
  buffers.
* A fresh feed (first block, or more than 1 s since the previous block)
  primes the wet and the dry ring with `kPrimeFrames = 4096` frames of
  silence, so wet audio flows from the first block with no dry-to-wet
  splice. The dry ring is delayed by exactly the same reserve. If the worker
  exhausts the reserve, the stage latches to the time-aligned dry ring for
  the rest of the feed and never flips back (switching between the two
  timelines repeats or skips speech). The latch is logged by the worker as
  `vst-async aligned-dry-latched` on `aether.vst`, one line per second.
* A topology change (entry added, removed, moved, enabled, bypassed, a load
  finishing, a master toggle) re-primes the stage instead of emptying it, so
  bypassing one plug-in mid-feed cannot trip the starvation latch.
* `VstChain::latencySamples()` adds
  `VstAsyncStage::kPipelineLatencyFrames` (`kChunkFrames + kPrimeFrames` =
  5120 frames, ~107 ms at 48 kHz) while the chain is async.
* Bridged x86 runtimes get `setProcessGraceMs(30)` in every scope (the TX
  chain gets it for all its entries): behind a deep ring the worker can
  afford to wait for a late helper reply instead of splicing dry chunks.

## Discovery and shell modules

`VstPluginScanner::scan(roots, describer, cacheFile)` walks the folders by
extension (`.vst3` files and bundle directories, `.dll` files) and then,
when a `ModuleDescriber` is given, opens every VST3 module through the
bridge's `acvst_describe()` and replaces the module's row by one
`PluginInfo` per audio-effect class the factory exports, with the class
name, vendor and `classUid` filled in. A module that cannot be described
keeps its file-name row with an empty `classUid`. The production describer
is `bridgeModuleDescriber()` (BridgeRuntime.h); `VstBrowserPane` runs the
whole scan on its worker thread.

This exists for shell modules. Waves installs one
`WaveShell1-VST3 <version>_x64.vst3` per licensed generation and every
Waves plug-in lives inside one of them (KK68's bench, 2026-09-24: 12, 18, 8
and 0 classes in the 14.12, 15.5, 16.0 and 16.2 shells, matching REAPER's
`reaper-vstplugins64.ini`). Without the expansion the browser showed the
four shell file names and the rack loaded the shell's first class. The
VST2 shell (`WaveShell1-VST 14.12_x64.dll`) is not enumerated: the VST2 shim
has no `effShellGetNextPlugin` support, and every plug-in in it is also in
a VST3 shell.

Describing a module means loading and unloading its DLL, which for Waves
takes about a second per shell, so results are cached in
`<AppLocalData>/vst-scan-cache.json` keyed by lower-cased path, file size
and modification time (for a bundle directory: its inner binary). The file
is rewritten after every scan with only the modules seen. A changed module
is described again; an unchanged one is never opened twice.

Bus geometry: the bridge negotiates the main input/output pair to the
host's stereo (or the plug-in's mono, up/down-mixing in `acvst_process`),
but `setBusArrangements()` and `ProcessData` always cover every bus the
plug-in declares. Aux input buses (sidechain / KEY EXT on Waves EMO-D5 and
most dynamics plug-ins) read a shared silent block with all silence flags
set; aux output buses write into throwaway scratch. The bridge log lists
each bus (name, channels, main/aux) on every load, followed by the
`setBusArrangements` attempts and their results, which is where to look
when a load reports "Activate failed".

Loading honours the class: `createBridgeRuntime()` calls
`acvst_load_clear_vst3_class(path, classUid, ...)`, which instantiates
exactly that class (or the first audio effect when the ID is empty, as
before) and fails with `ACVST_NO_AUDIO_EFFECT_CLASS` when the module no
longer exports it.

## State files

Each entry's component + controller state lives in
`<AppLocalData>/vst-state/<scope>/<stem>-<sha256[0:8] of the lowercased
path>.vststate` (`VstChain::statePathFor()`). An entry with a `classUid`
hashes `<path>#<uid>` and uses the plug-in name as the stem, so two plug-ins
out of one shell module never share a state file. The path is handed to the
runtime through `loadState()` right after a load, even before the file
exists; the bridge remembers it and auto-saves there on editor close and on
unload. The chain also saves explicitly on `closeEditor()` and before it
retires a runtime. Bridge diagnostics go to `<AppLocalData>/vst-bridge.log`.

## Settings keys

`AudioEngine` persists each chain as one compact JSON document in
`AppSettings` (app-wide, not per radio): `VstChainRx` and `VstChainTx`.
Written on every `entriesChanged` / `mastersChanged` signal, read once at
engine start. Document shape (`VstChain::toJson()`):

```json
{"version":1,"enabled":false,"bypassed":false,"wetMix":1.0,
 "entries":[{"path":"C:\\VST PLUGINS\\Ambience.dll","format":"vst2","name":"Ambience","enabled":true,"bypassed":false},
            {"path":"C:\\Program Files\\Common Files\\VST3\\WaveShell1-VST3 14.12_x64.vst3","format":"vst3",
             "classUid":"565354414E53536E7331207374657265","name":"NS1 Stereo","enabled":true,"bypassed":false}]}
```

`classUid` is present only for a class out of a multi-plug-in module;
`name` is what the rack shows until the load reports. `fromJson()`
reconciles against the loaded entries: a matching `(path, format,
classUid)` keeps its runtime, the rest are new loads, leftovers are
unloaded with a state save. Bitness is not persisted; it is re-probed on
load.

## Verification

### Startup and control/audio stalls (2026-10-14)

Master TX BYPASS temporarily disables the VST stage without saving that
temporary enable value. Saves triggered by the RX rack while TX is bypassed
serialize the pre-bypass TX enable choice. No settings schema changes.

Windows native VST2/VST3 loading waits for the shared plugin STA to finish
the command on the background loader. The former 30-second/hung-thread
timeout could reject queued startup loads and release a `LoadedPlugin` still
being constructed. A plugin that never returns from initialization can still
block loader shutdown; in-process hosting cannot safely cancel arbitrary
plugin code.

The x86 control wait dispatches synchronous Windows sent messages so editor
creation can talk to its host-owned window. It does not dispatch queued UI
input or timers, and retains the reply timeout and helper-death wakeup.
Native editor calls retain their existing timeout; this does not promise to
repair every third-party editor hang.

State capture/restore and audio processing share a per-plugin lock. Audio
now uses a nonblocking attempt: contention passes that block through dry
without faulting/disabling the entry, and wet processing resumes on the next
available block. State-file I/O takes place after releasing the capture lock.
This prevents a slow save from stopping TX audio delivery, but a temporary
change in processing may still be audible. It does not fix plugins whose
own `process()` call stalls.

`client_dsp_persistence_test` covers restarting during master bypass and
saves from the other rack. Windows `vst_bridge_threading_test` loads a
synthetic VST2 DLL through the production bridge, holds state capture for
500 ms, holds startup for 31 seconds with another queued load, and exercises
the control wait's owner messages, timeout and helper-death behavior. It
constructs no radio, discovery or audio device. The fixture is built under
`build-windows/test-fixtures`, outside the deployment DLL glob.

* `vst_chain_test` (`tests/tests.cmake`) covers the chain against an
  injected fake runtime, including the async stage (worker delay, starvation
  latch, reprime, async/sync selection by bitness) and the scanner.
* `aether-vst-smoke --plugin <path> [--format vst2|vst3] [--state-test]`
  loads one real plug-in headlessly; with the helper staged next to it, a
  32-bit `.dll` exercises the out-of-process path end to end.
  `--describe` prints a VST3 module's classes as the scanner sees them and
  `--class-uid <id>` loads one class out of a shell module.
