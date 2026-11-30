# SunSDR2 DX documentation hub

This directory is the durable handoff record for the ArtemisSDR-NXT fork. It
separates implementation status from protocol evidence and from future plans.

| Document | Purpose |
|---|---|
| [`FEATURE_LEDGER.md`](FEATURE_LEDGER.md) | What is implemented, where it lives, how it is tested, and what remains. |
| [`UPSTREAM_INTEGRATION.md`](UPSTREAM_INTEGRATION.md) | Repeatable procedure for applying the fork to a fresh AetherSDR checkout/release. |
| [`TX4_READINESS.md`](TX4_READINESS.md) | Dummy-load equipment, build gate, minimum-drive sequence, abort procedure, and first command list. |
| [`TX0_TX3_VERIFICATION.md`](TX0_TX3_VERIFICATION.md) | Requirement-by-requirement offline evidence and the remaining canonical build gate. |

New agents start with [`AGENTS.md`](../../AGENTS.md) and this directory.

## Current product boundary

ArtemisSDR-NXT is a native SunSDR2 DX application with working transmit, built
on AetherSDR v26.8.4-era source. It discovers the radio, establishes and keeps
alive the proprietary UDP session, receives 312.5 ksample/s IQ, presents a
full-capture panafall, demodulates all implemented RX modes through WDSP,
controls RX frequency/mode/filter/AGC/front-end/antenna, outputs PC audio,
transmits phone/CW/digital through the WDSP TXA path, and persists operator
state per band.

The display retains the complete 312.5 kHz capture. The current Aether WDSP RX
path receives a phase-matched 192 kHz resample. CPAN tunes inside its safe
passband; selecting a visible frequency outside that passband automatically
recenters the radio so a displayed signal cannot remain selected but silent.

The SunSDR backend advertises `canTransmit = true`: transmit is implemented,
tested, and functional. All TX intent — UI MOX/TUNE, CAT, TCI, hardware PTT —
routes through the one serialized TX session controller; active MOX/TUNE state
is never persisted or restored. Any TX change follows the TX plan and the TX4
dummy-load readiness procedure.

An explicitly enabled `sunsdr-tx-sim` family exercises TX through the normal
UI/CAT/TCI/audio seams. Its injected transport is network-incapable and
retains generated commands/IQ only in bounded memory; it cannot address a
radio. This simulation family is structurally separate from the physical
backend, which publishes TX itself.

## Windows installer

To rebuild the Windows installation EXE, install Inno Setup 6 and run
`./rebuild-installer.ps1 -Jobs 12` from the repository root. Use `-IsccPath`
if the compiler is not in a standard location. This invokes the canonical
application builder, verifies bundled dependencies and DPI awareness, and
writes the installer and its SHA-256 file to
`../../output/installers` relative to the repository root. The build step
retries a failed compile up to three times: cl.exe dies at random on the
build machine (C1001, a CPU fault), and Ninja resumes at the failed step, so a
real error still stops the script within seconds. Object files written while
Windows itself crashed can be left corrupt (`CVTRES ... is corrupt` at link);
delete the named `.obj` and rebuild. The installer retains the existing ArtemisSDR-NXT install
name and shortcuts. It does not bundle the operator's settings or ASR models.

### PowerShell asks "Do you want to run" before every script

Cause, found 2026-10-01: the Codex CLI sandbox (`[windows] sandbox =
"elevated"` in `~/.codex/config.toml`) puts a Low mandatory integrity label
with inheritance on this checkout so its restricted processes can write
here. urlmon treats low-integrity files as Internet-zone content, exactly
like a browser download, with no `Zone.Identifier` stream involved, and
Windows PowerShell 5.1 under the machine's Unrestricted policy then prompts
for every script. `Unblock-File` does nothing because there is no stream.
Check and fix with:

```powershell
icacls . | findstr Mandatory          # "Low Mandatory Level:(OI)(CI)(NW)" = labelled
icacls . /setintegritylevel "(OI)(CI)M"   # back to normal; propagates down the tree
```

Codex may label the tree again on its next run. `rebuild-installer.ps1`
therefore sets the execution policy to Bypass for its own process before it
calls the packaging scripts, so those never prompt; at worst the script you
typed asks once. The `.sh` wrappers already run with Bypass. Setting the
policy for your user is the operator's decision and is not done by any
script here.

### CPU-only installer (testers without an NVIDIA GPU)

The canonical build links ggml's CUDA backend into the executable, so
`cublas64_13.dll` is a static import: the two cuBLAS DLLs are 477 MB of
the 767 MB payload and the executable carries another 113 MB of CUDA fat
binaries. Dropping the DLLs from the installer would therefore stop the
application from loading on every machine. `./rebuild-installer-cpu.ps1
-Jobs 12` (the same as `./rebuild-installer.ps1 -NoCuda`) builds a
separate variant linked without the CUDA and Vulkan ASR backends: Copy
Assist runs whisper on the CPU, everything else is identical. It uses
`build-windows-cpu` and `../../output/AeatherSunSDR-cpu`, so the canonical
CUDA build, deployment and installer are never touched, and it writes
`AetherSDR-v<version>-<hash>-Windows-x64-cpu-setup.exe` with its `.sha256`
beside the others. The payload audit refuses to package the
variant if any image still imports or ships a CUDA runtime DLL, and the
installer deletes stale cuBLAS DLLs when it is installed over a CUDA
build. Give the CUDA installer only to operators with an NVIDIA GPU;
there it still falls back to the CPU at run time when no device is found,
it just costs them the download.

## Crash reports from a tester (Windows)

Since 26.9.3.28 a crash leaves two things in `%LOCALAPPDATA%\aethersdr\logs`:
the log with a final line `aether.crash: ... <module>+0x<offset> ... minidump
<path>`, and `crash-<timestamp>.dmp` (about 200 KB; no data segments). Ask
for both, plus the version. To read them here, with the build directory that
produced that version still present (`build-windows`, or `build-windows-cpu`
for the CPU installer):

```powershell
& "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe" -z crash-....dmp -y build-windows -c "!analyze -v; q"
```

`!analyze -v` prints the faulting stack with source lines. The PDB is
written by every build (`/Z7` + `/DEBUG`, see CMakeLists.txt), is not
deployed, and is not archived: it lives only in the build tree, and a dump
matches only the exact link that produced it. So the symbols for an
installer that is out with a tester exist until the next build of that
tree. Copy `AetherSDR.pdb` aside by hand before rebuilding if a crash
report on that installer is still expected.
`AETHER_CRASH_SELFTEST=1` in the environment makes the application fault on
purpose right after logging starts, to prove the dump and log line work on a
given machine.

When the crash is on launch and the radio is on, the tester can break the
loop without a rebuild: from a command prompt in the install directory,
`AeatherSunSDR.exe --config set AutoConnectToLastRadio False`, then start
the application and connect by hand. `AeatherSunSDR.exe --config export`
prints a sanitized dump of their settings store for the report.

## Maintenance rule

Every material SunSDR change must update the ledger in the same commit. Record:

- user-visible behavior;
- source owner(s);
- tests or hardware verification;
- persistence effect;
- upstream conflict risk;
- whether protocol evidence is confirmed, inferred, or still open.

## Routed/VPN access through the Artemis bridge

ArtemisSDR-NXT can use the same `Artemis.SunSDR.Bridge` relay as ArtemisSDR-Next.
Run the bridge on a computer that can reach the radio's LAN and is also
reachable from the Aether computer over the VPN:

```bash
dotnet run --project ../ArtemisSDR-Next/tools/Artemis.SunSDR.Bridge -- \
  --radio 192.168.1.50 --advertise 10.8.0.10
```

Replace `192.168.1.50` with the physical radio address and `10.8.0.10` with
the bridge computer's VPN address. Permit inbound UDP 50001 and 50002 on the
bridge computer. In Aether, open **Connect to Radio → Connect by IP**, choose
**SunSDR2 DX / Artemis Bridge**, enter `10.8.0.10`, and click **Connect by IP**.
Aether follows Artemis's **Use Bridge** behavior: it accepts the manually
specified endpoint without requiring a discovery reply, then the ordinary
SunSDR connection handshake verifies that endpoint using control on UDP 50001
and the IQ/keepalive stream on UDP 50002.

The bridge supports one active client at a time. This relay does not encrypt or
authenticate SunSDR traffic; expose it only through a trusted VPN, not directly
to the public internet. Direct LAN discovery and direct-IP operation are
unchanged.
