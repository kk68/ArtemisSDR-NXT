# ArtemisSDR-NXT — Technical notes

Developer-facing status, architecture, build and verification notes. For users,
start with the [README](README.md) and [START_HERE.md](START_HERE.md).

## Implementation status

ArtemisSDR-NXT is a functional desktop application for the Expert Electronics
**SunSDR2 DX**. It discovers and connects to the radio, receives its native
312.5 ksample/s IQ stream, renders the panadapter and waterfall, demodulates
signals through WDSP, and sends audio to the PC.

Transmit is **implemented, tested, and functional** on both the SunSDR2 DX and
the ANAN-7000DLE flows: each physical backend advertises
`canTransmit = true`. Every TX intent — UI MOX/TUNE, CAT, TCI, and hardware
PTT — passes through the one serialized TX session controller, active
MOX/TUNE state is never persisted or restored, and automated tests and
simulation remain structurally unable to key a physical radio. The staged TX
plan and the TX4 dummy-load readiness checklists remain the binding procedure
for any TX change or station re-certification.

| Area | Current status |
|---|---|
| SunSDR2 DX discovery and direct-IP connection | Working |
| Proprietary UDP bootstrap, commands, keepalive, and shutdown | Working |
| Native 312.5 ksample/s IQ reception | Working |
| USB, LSB, DSB, AM, SAM, CWU/CWL, DIGU/DIGL, NFM, WFM receive | Working |
| RX filters, AGC mode/gain, ATT/preamp, two HF antennas | Working |
| PC receive audio and S-meter calibration | Working |
| Full-capture panadapter/waterfall, CPAN, zoom, cached history | Working; visual tuning continues |
| Per-band frequency, mode, filter, AGC, antenna, step, and display state | Working |
| SunSDR2 DX transmit (phone, CW, digital) | Working; implemented, tested, and enabled (`canTransmit = true`) |
| RX2 physical receiver (own panadapter); up to 4 slices, 2 per receiver | Working; RX2-B and dual-audio listening checks pending |

The complete implementation and verification record is maintained in
[`docs/sunsdr/FEATURE_LEDGER.md`](docs/sunsdr/FEATURE_LEDGER.md).

## Start here

Agents and maintainers must read:

1. [`AGENTS.md`](AGENTS.md) — automatically discovered project and fork rules.
3. [`docs/sunsdr/README.md`](docs/sunsdr/README.md) — documentation index.
4. [`docs/sunsdr/FEATURE_LEDGER.md`](docs/sunsdr/FEATURE_LEDGER.md) — exact feature status.
5. [`docs/sunsdr/UPSTREAM_INTEGRATION.md`](docs/sunsdr/UPSTREAM_INTEGRATION.md) — moving the fork to a newer AetherSDR release.

Packet capture, sniffing, and interception are explicitly outside this
project's protocol-development process.

## Architecture

```text
SunSDR2 DX
  ├─ discovery/control UDP ── SunSdrDiscovery / SunSdrTransport
  └─ 312.5 ksample/s IQ UDP ─ SunSdrStream
                                  │
                  ┌───────────────┴────────────────┐
                  │                                │
            native panafall                 matched I/Q resample
          and history cache                    to 192 kHz
                  │                                │
          SpectrumWidget                    Hl2RxDsp / WDSP
                                                   │
                                             app audio
```

The display retains the complete 312.5 kHz capture. The current WDSP path uses
a phase-matched 192 kHz resample. CPAN shifts the receiver inside its safe DSP
range. Selecting a visible signal beyond that range invokes edge-follow and
recenters the radio, preventing a selected signal from remaining visible but
inaudible.

SunSDR-specific code lives in:

```text
src/core/backends/sunsdr/
```

Generic models, persistence, display, WDSP, audio, and UI seams are
extended only where the behavior is genuinely shared.

## Windows build, deploy, and launch

The actively verified product build is Windows x64 using Visual Studio 2022,
CMake, Ninja, and a Qt 6 `msvc2022_64` kit. The project build scripts locate the
installed toolchain and reuse one canonical build and deployment location.

From PowerShell:

```powershell
# Build and deploy without launching
.\rebuild-and-launch.ps1 -NoLaunch

# Build, deploy, and launch
.\rebuild-and-launch.ps1

# Build one focused test target
.\rebuild-and-launch.ps1 -Target sunsdr_backend_test -NoLaunch
```

From WSL or Git Bash:

```bash
./rebuild-and-launch.sh -NoLaunch
./rebuild-and-launch.sh
./rebuild-and-launch.sh -Target sunsdr_backend_test -NoLaunch
```

The scripts reuse:

```text
Build:  ./build-windows
Deploy: ../../output/ArtemisSDR-NXT
Binary: ../../output/ArtemisSDR-NXT/ArtemisSDR-NXT.exe
```

To launch the already-deployed application without rebuilding:

```powershell
.\launch-artemissdr-nxt.ps1
.\launch-artemissdr-nxt.ps1 -Restart
```

From WSL or Git Bash:

```bash
./launch-artemissdr-nxt.sh
./launch-artemissdr-nxt.sh -Restart
```

Do not create a new build directory for each change. Generated builds,
deployment outputs, runtime downloads, logs, and temporary binaries must remain
outside Git.

If Qt is not auto-detected, provide the MSVC Qt kit explicitly:

```powershell
.\rebuild-and-launch.ps1 -QtDir C:\Qt\<version>\msvc2022_64
```

## Focused verification

The primary SunSDR-related targets are:

```text
sunsdr_protocol_test
sunsdr_stream_test
sunsdr_transport_test
sunsdr_backend_test
fft_heat_map_test
bandstack_scoped_test
radio_state_memory_test
```

Example:

```powershell
.\rebuild-and-launch.ps1 -Target sunsdr_protocol_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_stream_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_transport_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_backend_test -NoLaunch
.\rebuild-and-launch.ps1 -NoLaunch
```

After changes to connection, DSP, audio, tuning, persistence, or panafall code,
perform the RX-only hardware smoke checklist in
[`docs/sunsdr/UPSTREAM_INTEGRATION.md`](docs/sunsdr/UPSTREAM_INTEGRATION.md).

## Transmit status and safety plan

Transmit is implemented, tested, and enabled (`canTransmit = true`) on the
physical SunSDR2 DX and ANAN-7000DLE backends. It was developed through a
staged plan; the stages below are the historical safety record and remain
the binding
procedure for any TX change or station re-certification:

1. **TX0:** freeze protocol evidence and create a transport-isolated safety harness.
2. **TX1:** implement and exhaustively test the serialized TX session state machine.
3. **TX2:** implement WDSP TXA, rate conversion, packetization, pacing, and offline spectral tests.
4. **TX3:** integrate UI, microphone, TUNE, CAT, TCI, meters, and simulation while real TX remains inhibited.
5. **TX4:** operator-controlled minimum-drive testing into a rated dummy load.
6. **TX5:** enable the backend capability only after certification and complete RX regression.

All MOX sources must pass through one session controller. Automated tests must
be structurally unable to key a physical radio. Active MOX/TUNE state must
never be persisted or restored.

## Updating from public AetherSDR

ArtemisSDR-NXT is maintained as a patch series over public AetherSDR. The
recorded initial upstream base is:

```text
586223dee0be201f8a4a2318562fe08e14e52b40
```

Use the backup, `format-patch`, reviewed rebase, `range-diff`, focused tests,
and live RX procedure in
[`docs/sunsdr/UPSTREAM_INTEGRATION.md`](docs/sunsdr/UPSTREAM_INTEGRATION.md).
Never copy this tree over a new upstream checkout or resolve conflicts with a
blanket `ours`/`theirs` strategy.

## Repository

- Project home: `https://github.com/kk68/ArtemisSDR-NXT`
- Upstream source base: `https://github.com/aethersdr/AetherSDR` (fetch-only)
- Update the feature ledger with every material SunSDR change.
- Preserve the GPL-3.0 license and upstream attribution.
