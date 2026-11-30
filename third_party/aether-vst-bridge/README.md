# aether-vst-bridge — VST2/VST3 host bridge

Vendored from ArtemisSDR-Next 19e2703a8251de5eb79389b86b5ee2a0a80daef5 on 2026-09-18
(`native/clear_vst3_bridge/`, `native/portability/artemis_export.h`,
`native/vst2_x86_host/`), same author as this repository.

## Licence

All bridge sources here (`clear_vst3_bridge.cpp/.h`, `artemis_vst2.h`,
`artemis_vst2_ipc.h`, `artemis_export.h`, `vst2_x86_host/main.cpp`) are
**GPL-2.0-or-later**; their SPDX headers are kept as-is. The Steinberg VST3
SDK they compile against lives in the git submodule `third_party/vst3sdk`
(pinned to `58f8da79`, v3.8.0 build 66 + 2, **MIT** — see its `LICENSE.txt`).
Only the SDK's `base/`, `pluginterfaces/` and `public.sdk/` sub-submodules are
initialised; `vstgui4`, `cmake`, `doc` and `tutorials` are never fetched.
`artemis_vst2.h` is a clean-room declaration of the VST 2.x binary interface
and contains no Steinberg VST2 SDK code.

`rebuild-and-launch.ps1` stages the SDK automatically before configuring, and
passes `-DREQUIRE_VST=ON` so a missing checkout is a hard configure error
rather than a binary whose rack reports "VST hosting is not built in this
binary". To stage it by hand, run the same idempotent helper:

```
powershell -ExecutionPolicy Bypass -File scripts/setup/setup-vst3sdk.ps1
```

or drive the submodules directly:

```
git submodule update --init third_party/vst3sdk
git -C third_party/vst3sdk submodule update --init base pluginterfaces public.sdk
```

## Deviations from the ArtemisSDR-Next sources

2026-10-14 host fixes: native startup commands now complete on the shared STA
without a timeout releasing their borrowed instance; `control_wait.h` services
sent owner-window messages during x86 editor IPC without pumping queued UI;
audio uses nonblocking dry passthrough during state capture/restore, and state
file writes happen after releasing the processing lock. Regression coverage:
`vst_bridge_threading_test`. These are additional local deviations from the
original import described below; see `docs/architecture/vst-plugin-hosting.md`
for limits and lifecycle behavior.

* `clear_vst3_bridge.h` includes `artemis_export.h` from this directory
  instead of `../portability/`.
* `artemis_export.h` gains an `AETHER_VST_BRIDGE_STATIC` branch that collapses
  `ARTEMIS_EXPORT` to nothing. The bridge is a **static library** here
  (`aether_vst_bridge`), linked into `aethercore` and the `aether-vst-smoke`
  CLI; nothing is `dllexport`ed.
* `clear_vst3_bridge.cpp` is byte-identical apart from one comment block in
  `av2b_launch_and_load` explaining helper-exe resolution (below).
* `vst2_x86_host/main.cpp` is byte-identical apart from its two `#include`
  lines, which now point at `../artemis_vst2*.h` (the headers sit one level
  up in this layout instead of in a sibling `clear_vst3_bridge/` folder).
* `vst2_x86_host/CMakeLists.txt` has updated path comments only.

The macOS/Linux editor code in `clear_vst3_bridge.cpp` is left intact but
sits behind `__APPLE__` / `__linux__` guards, so it never compiles on this
Windows-only target. The Windows STA/editor path is untouched (proven on
hardware in ArtemisSDR-Next).

## Build targets

| Target | Kind | Built by | Notes |
|---|---|---|---|
| `aether_vst_bridge` | STATIC lib | root CMake when `ENABLE_VST` (default ON) and `WIN32` and the SDK submodule is present | C++17 minimum (root builds C++20); PRIVATE include of the SDK; links `user32 ole32`; defines `AETHER_VST_BRIDGE_STATIC` PUBLIC. `aethercore` gets `HAVE_VST` PUBLIC and links it PRIVATE. |
| `aether-vst-smoke` | console exe | root CMake, same gate | `tools/vst_smoke_host.cpp` — headless smoke host, no Qt, no audio devices. |
| `artemis-vst2-x86-host` | 32-bit exe | `rebuild-and-launch.ps1` (full `AetherSDR` target only), as a separate CMake tree | `vst2_x86_host/` cannot be part of the x64 root build; the script configures and builds it under `vcvars32` in `build-windows-vst2-x86/` and stages the exe. Static CRT (`MultiThreaded`), links `user32 shell32` only. |

### Where the 32-bit helper must live

`av2b_launch_and_load` finds the helper with
`GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, &av2b_launch_and_load)`
and looks for `artemis-vst2-x86-host.exe` in that module's directory. In
ArtemisSDR-Next that module was the bridge DLL; here the bridge is static, so
the module is the executable itself. The helper therefore has to sit next to
`AetherSDR.exe` (deploy dir: next to `AeatherSunSDR.exe`) and next to
`aether-vst-smoke.exe` for CLI testing. When it is missing, loading a 32-bit
VST2 `.dll` returns `ACVST_FILE_NOT_FOUND` with a `vst2-x86: helper missing:`
line in the bridge log.

### How the helper is built and staged

`rebuild-and-launch.ps1` (and its `.sh` wrapper) builds the helper after the
main `AetherSDR` target, gated on `vst2_x86_host/CMakeLists.txt` existing:

1. `vcvars32.bat` is taken from the same `VC\Auxiliary\Build` directory as the
   `vcvars64.bat` the script already resolves. It is called with
   `-vcvars_ver=<toolset>` where `<toolset>` is the MSVC version parsed from
   `CMAKE_CXX_COMPILER` in `build-windows\CMakeCache.txt` (fallback: the newest
   toolset with `bin\Hostx64\cl.exe`), so the helper is compiled by the
   same compiler as the application even on a machine with several toolsets
   installed. The `LIB` and tool-`PATH` pins of the cmd wrapper switch to the
   `x86` SDK libraries and the `Hostx64` tool directory.
2. `cmake -S third_party/aether-vst-bridge/vst2_x86_host -B build-windows-vst2-x86 -G Ninja -DCMAKE_BUILD_TYPE=Release`
   followed by `cmake --build build-windows-vst2-x86`. The build directory is
   a sibling of `build-windows` and is not tracked.
3. The exe is copied into `build-windows\` (next to `AetherSDR.exe` and
   `aether-vst-smoke.exe`) and, through the payload copy loop, into the
   deploy directory (`..\..\output\AeatherSunSDR`).

If `vcvars32.bat` or an x86-capable toolset is missing the step logs a
warning and the build continues without 32-bit VST2 support. The exe uses
the static CRT, so `packaging\windows\check-deploy-dependencies.ps1` sees only
OS imports (`kernel32`, `user32`, `shell32`, ...) and it needs no allow-list
entry there. A focused target build (`-Target <test>`) does not build the
helper.

One helper process is spawned per loaded 32-bit entry; it exits when the
entry is unloaded, when the shared-memory mapping goes away, or when the
parent process dies (watchdog thread), so no `artemis-vst2-x86-host.exe`
survives the application or the smoke CLI.

## C API summary (`clear_vst3_bridge.h`, ABI 1)

All functions return an `acvst_status_t` (`ACVST_OK == 0`) unless noted.
Audio buffers are planar float32: `[ch0 frames][ch1 frames]...`.

| Function | Purpose |
|---|---|
| `acvst_init(ACVST_ABI)` / `acvst_shutdown()` | Process-wide bring-up / tear-down. |
| `acvst_load_clear_vst3(path, channels, sample_rate, max_block, &h)` | Load a `.vst3` (file or bundle dir); first audio-effect class. |
| `acvst_load_clear_vst3_class(path, class_uid, channels, sample_rate, max_block, &h)` | Same, but instantiate the audio-effect class with that 32-hex ID (NULL/empty = first). The way to pick one plug-in out of a shell module such as Waves' WaveShell. AetherSDR addition. |
| (bus handling) | Main in/out pair negotiated to the host's channel count; every other bus the plug-in declares is still named in `setBusArrangements` and present in `ProcessData` — aux inputs read silence, aux outputs are discarded. AetherSDR addition. |
| `acvst_describe(path, out_json, cap, &len)` | List a module's audio-effect classes as a JSON array of `{uid,name,category,vendor}` without activating anything. Loads and unloads the module on the calling thread. |
| `acvst_load_vst2(path, channels, sample_rate, max_block, &h)` | Load a VST 2.x `.dll` (x64 in-process; x86 through the helper). |
| `acvst_process(h, in, out, frames)` | Realtime-safe block processing (`frames <= max_block`). |
| `acvst_get_latency_samples(h)` | Returns latency in samples (not a status). |
| `acvst_set_param(h, id, normalized)` | Queue a normalized parameter edit for the next block. |
| `acvst_get_param_count(h, &n)` / `acvst_get_param_info(h, i, &info)` | Parameter enumeration (`acvst_param_info_t`: id, flags, default, current, UTF-8 title). Creates the edit controller on first use. |
| `acvst_save_state_file(h, path)` / `acvst_load_state_file(h, path)` | Component+controller state persistence. |
| `acvst_editor_open(h, title)` / `acvst_editor_close(h)` / `acvst_editor_is_open(h)` | Native plug-in GUI on a dedicated STA thread. |
| `acvst_set_editor_owner(h, hwnd)` | Owner window for subsequently opened editors. |
| `acvst_set_process_grace_ms(h, ms)` | Grace window for late blocks around editor/state operations. |
| `acvst_set_log_path(path)` | Append diagnostics to a file (NULL/empty disables). |
| `acvst_unload(h)` | Release a handle. |

Threading contract: `acvst_init`/load/unload/set_param on a control thread,
`acvst_process` on the audio thread; the caller serialises process against
unload (the bridge does not).

## Smoke host

```
aether-vst-smoke --plugin "C:\Program Files\Common Files\VST3\Clear.vst3"
aether-vst-smoke --plugin "C:\VST PLUGINS\ReLife_x64.dll" --format vst2 --state-test
aether-vst-smoke --plugin "C:\VST PLUGINS\Ambience.dll" --format vst2        # 32-bit: goes through the helper
```

Options: `--plugin <path>` (required), `--format vst2|vst3` (inferred from a
`.dll` extension when omitted), `--state-test`, `--param-id <id>`,
`--sample-rate <hz>` (48000), `--block <frames>` (512), `--blocks <n>` (16),
`--log <file>`. It loads at 2 channels, pushes a 1 kHz tone through N blocks,
prints status names, latency, parameter count and RMS in/out, and exits 0 on
success (1 on a bridge failure, 2 on usage errors).
