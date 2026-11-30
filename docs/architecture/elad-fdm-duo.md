# ELAD FDM-DUO backend architecture proposal

**Status:** Research complete; proposed architecture, implementation not started.
**Research date:** 2026-09-08.
**Operator objective:** Full native receive and transmit in ArtemisSDR-NXT.
**Initial platform:** Windows x64, with platform-specific transport isolated.
**Code baseline inspected:** `5094a46f3b14c17530fd36a17a9836db1b382d35`, with
the existing ASR-related working-tree changes present.

This document preserves the feasibility investigation for later work. It is
not a completed implementation, approved implementation RFC, or hardware
certification. Evidence consists of manufacturer documentation, static source
and package inspection, and the current Aether backend code. No ELAD radio was
connected, no ELAD driver was installed, and no RX, TX, or packet capture was
performed during this investigation.

## Recommendation and scope

Full RX/TX appears feasible. Begin with a time-boxed feasibility phase on an
available or borrowed unit. Commit to the larger implementation after proving
native USB acquisition, control of the receive sample rate, and safe transmit
failure behavior. Source availability and another application's successful TX
support reduce uncertainty, but do not establish Aether interoperability.

The intended product supports receive DSP, spectrum/waterfall, PC audio,
Copy Assist, recording, and certified transmit modes with microphone/digital
audio, PTT, tune, split, meters, and CAT/TCI integration. Start with one receiver
and extend slice/channel count after the stream and tuning model is proven.
CW, physical microphone/PTT/paddles, and front-panel interaction need explicit
acceptance tests before being advertised.

Remote hosting, Linux/macOS hardware certification, maximum receiver count,
accessory/amplifier management, firmware updating, and comprehensive hardware
memory editing are separate scope decisions. Windows-first validation must
preserve builds and existing functionality on other platforms. Follow the
project's [governance](../../GOVERNANCE.md) and
[backend boundaries](../../AGENTS.md) when this proposal becomes implementation.

## Hardware and interfaces

The DUO is a standalone and PC-operated direct-sampling transceiver covering
approximately 10 kHz to 54 MHz. It transmits on 160 m through 6 m at nominal
5 W, with higher maximum settings on some bands. It has a 16-bit ADC and
advertises receiver streaming from 192 ksps to 6.144 Msps. ELAD's software also
supports dual-channel configurations and multiple virtual receivers. Those
software receiver counts are not automatically Aether capabilities. There is
no native 2 m support. See [ELAD's product specifications](https://www.eladit.shop/fr/Transceiver-SDR-FDM-DUO-p209053128).

| Physical connection | Purpose | Proposed Aether responsibility |
|---|---|---|
| RX USB | Receiver IQ stream | USB transport, decoding, tuning, spectrum and demodulation |
| CAT USB | Serial commands and status | Ordered control transactions and authoritative readbacks |
| Audio/TX USB | Audio and transmit data | Dedicated transmit output and device-loss handling |

CAT uses an FTDI serial interface with ELAD extensions and a subset of the
Kenwood TS-480 command set. The three connections are documented in the
[manufacturer manual, pp. 10–11 and 40](https://www.eladit.com/get-file?path=sdr%2FFDM-DUO%2FELAD+FDM-DUO+-+User+Manual+v2.13+EN+-+User+Manual.pdf).

## Evidence and remaining protocol gaps

### Receive transport

The principal implementation reference is ELAD's GPLv3-or-later
[gr-elad-3.8 source archive](https://www.eladit.com/get-file?path=sdr%2FLinux%2Fgr-elad-3.8.tgz),
particularly `lib/fdm_source_c_impl.cc`. Static inspection found:

- DUO USB identity `1721:061a`, interface 0, bulk IN endpoint `0x86`.
- Asynchronous transfers of 12,288 **bytes**, not complex samples.
- DUO control operations through vendor request `0xE1`, including FIFO control,
  tuning, CAT forwarding and status.
- Signed little-endian 32-bit components in the lower-rate decode path;
  the 6.144 Msps path uses 16-bit components. These are source-observed formats,
  not hardware-verified formats for every DUO configuration.
- Calibration and format selection depend on the configured rate parameter.
  **No DUO sample-rate-setting command was found.**

The archive's SHA-256 at inspection was
`8bc4d84c626c717cd63ac4fad5ddadb1545d55cb7d2260ac0210038c7c79d5a9e`.
Retain upstream attribution and license notices if reusing code.

The additional manufacturer
[duo-usb-sample archive](https://www.eladit.com/get-file?path=sdr%2FFDM-DUO%2FLinux%2FBeta%2Fduo-usb-sample.tgz)
contains frequency readback but also lacks sample-rate selection. It has no
explicit license header; treat it as a published reference rather than
assuming the same reuse terms as gr-elad.

The first protocol question is how to cold-start, select, confirm and restore
a known receive rate without relying on a previous ELAD software session.
Setting a decoder's rate parameter does not configure the radio.

### Windows driver and DLL options

The inspected [official driver package](https://www.eladit.com/get-file?path=sdr%2FFDM-DUO%2FDrivers%2Felad_fdm_driver.zip)
contains a WinUSB INF with x86 and AMD64 sections explicitly matching
`VID_1721&PID_061A`. A direct x64 WinUSB transport is therefore the preferred
candidate. The package's installation/signature compatibility and operation on
the actual Windows system remain untested; do not assume a custom kernel
driver or Zadig rebinding is required.

The examined DUO-specific `ExtIO_ELAD_FDMDUO_1536k_v0_02.dll` and required
`ExtIOmc_ELAD_FDMDUO.dll` are both x86 binaries. They cannot load directly into
the current x64 application. A separate 32-bit broker is a possible fallback,
with additional deployment and lifecycle cost. See the
[DUO ExtIO directory](https://www.eladit.com/en/download?path=sdr%2FFDM-DUO%2FExtIO%20Dlls%20for%20use%20with%20third%20party%20software%2FExtIO_Winrad_library_0_02).

ELAD also publishes
[64-bit S2 ExtIO libraries](https://www.eladit.com/en/download?path=sdr%2FFDM-S2%20Sampler%2FExtIO%20Dlls%20for%20use%20with%20%20third%20party%20software%2FExtIO_Winrad_library_Release_3_04%2F64bit).
Their presence does not prove DUO compatibility. A current public x64 DUO SDK
was not established by this investigation; its absence was not proven either.

### Transmit evidence

SDR Console implements DUO transmit using stereo 16-bit IQ at 48 kHz through
the USB audio playback endpoint. Its documented arrangement uses standalone
split, VFO-A as RX center, and VFO-B for TX. VFO-B is set to USB while the
software controls actual modulation. Its computer-controlled mode has
limitations for the radio-connected microphone and footswitch. This is useful
interoperability evidence, not a complete implementation specification. See
[SDR Console's DUO implementation](https://www.sdr-radio.com/elad-transceiver).

The [ELAD manual, pp. 39–40, 49–50, 59 and 62–65](https://www.eladit.com/get-file?path=sdr%2FFDM-DUO%2FELAD+FDM-DUO+-+User+Manual+v2.13+EN+-+User+Manual.pdf)
documents source selection, TX/RX commands, status, power controls and meters.
It requires periodic `IQ1;` renewal to maintain IQ mode, but gives no timeout
duration or guarantee that expiry releases PTT. The tune timeout is separate.
Changing transmitter enable is prohibited during TX, so it cannot substitute
for an emergency unkey operation.

Open TX facts: I/Q channel order and sign, scaling, center-frequency convention,
priming/draining, renewal interval, and behavior after audio loss or USB loss.
The manual also documents stored CW messages and DTR keying; these do not
establish continuous software CW or the desired paddle experience.

### Other software references

| Reference | Useful evidence | Boundary |
|---|---|---|
| [Hamlib FDM-DUO, pinned revision](https://github.com/Hamlib/Hamlib/blob/38f22f74899d0bd3f40d66bac64ba5440e6af910/rigs/elad/fdm_duo.c) | Established serial CAT implementation | Does not supply IQ streaming or TX audio; apparent inherited power/capability entries must not override ELAD specifications |
| [SoapyELAD, pinned revision](https://github.com/DisagioDigitale/SoapyELAD/blob/52dcf720a3d0a585bfe613a4e7b825dd07008a19/README.md) | Another ELAD integration example | Examined scope is FDM-S2 receive on Linux |
| [SDRoxide ELAD source, pinned revision](https://github.com/dividebysandwich/sdroxide/blob/6f0ee127bca3db5d8a37e01c852ae2875c3173ec/src/elad_source.rs) | Alternative device/control structure | Explicitly hardware-unverified; duplicated mono TX audio does not validate the complex-IQ approach |

Prefer manufacturer evidence when references conflict. No examined project
establishes a complete, proven, directly reusable DUO RX/TX backend for Aether.

## Proposed architecture

```mermaid
flowchart LR
    R[FDM-DUO] -->|RX USB IQ| RX[Receive DSP and spectrum]
    RX --> UI[Aether models and UI]
    UI <--> CTRL[ELAD backend and TX controller]
    CTRL <-->|CAT USB| R
    UI -->|Mic or digital audio| TX[WDSP transmit processing]
    TX -->|48 kHz stereo IQ via USB Audio| R
    CTRL -->|Arm, stop and fault| TX
```

Implement the family under `src/core/backends/elad/`, in `libaethercore`.
Candidate responsibilities are `EladBackend`, USB receive transport, CAT codec
and transport, receive DSP adaptation, transmit DSP/output, and one serialized
TX session controller. These names and class boundaries are proposals; avoid
introducing a general plugin framework for one radio.

### Existing integration points

| Existing owner | Reuse or required change |
|---|---|
| [IRadioBackend](../../src/core/backends/IRadioBackend.h) | Existing commands, normalized signals, audio and keying seams; `RadioConnectRequest::params` can carry backend-specific connection data |
| [RadioModel](../../src/models/RadioModel.cpp) | Register the new family and carry device association through connection setup |
| [RadioDiscovery](../../src/core/RadioDiscovery.h) | Current `RadioInfo` is network-shaped; USB identity needs an additive representation |
| [MainWindow session wiring](../../src/gui/MainWindow_Session.cpp) | Integrate enumeration and lifecycle through models; keep USB/CAT details below the backend seam |
| [RadioCapabilities](../../src/core/backends/RadioCapabilities.h) | Truthful bands, modes, power, slices, TX and persistence domains |
| [WdspChannel](../../src/core/dsp/WdspChannel.h) | Shared RX/TX modulation, filters, AGC and processing |
| [Hl2RxDsp](../../src/core/backends/hl2/Hl2RxDsp.h), [Hl2Spectrum](../../src/core/backends/hl2/Hl2Spectrum.h), [Resampler](../../src/core/Resampler.h) | Receive building blocks already used by SunSDR |
| [SunSdrTxDsp](../../src/core/backends/sunsdr/SunSdrTxDsp.h) | Reference for modulation/reset/level behavior; its SunSDR packet and final resampling path is not an ELAD transport |
| [SunSdrTxSessionController](../../src/core/backends/sunsdr/SunSdrTxSessionController.h) | Reference for serialization and failure tests; ELAD needs its own protocol transactions |

The inspected seam supplies float32 stereo RX audio at 24 kHz and accepts
int16 stereo TX audio with an explicit sample rate. Preserve both speaker and
per-slice decoder feeds, including their different mute semantics. Existing
NR, ASR, recordings and TCI can then consume normalized outputs. Recheck these
contracts against current headers before implementation.

The current SunSDR code already declares TX capability and its ledger records
live TX evidence, despite older start/README prose describing RX-only status.
Use current code and the [feature ledger](../sunsdr/FEATURE_LEDGER.md) when
assessing reusable behavior; do not treat all SunSDR TX modes as certified.

### Device identity, state and persistence

Associate the IQ device, CAT port and USB audio endpoint with one radio using
stable device identifiers where available. A friendly audio name or changing
COM number alone is insufficient. Support explicit association when automatic
matching is ambiguous; loss of an endpoint must affect the same session.

Keep hardware center frequency, software slice frequency and TX frequency
distinct. Front-panel status must converge into models without command echo
loops. Decide radio-versus-client ownership per setting: the DUO has hardware
state and memories, so copying SunSDR/HL2 persistence wholesale is inappropriate.
Use `AppSettings` and versioned radio feature documents through existing
settings APIs. Never persist or restore active MOX, tune, PTT or CW key state.

### Receive pipeline

Use bounded acquisition buffers independent of GUI/display work. Validate
sample format, alignment, actual rate and frequency mapping before DSP.

SDR Console reports delivery intervals of 64 ms at 192 kHz and 8 ms at
1.536 MHz, making 1.536 Msps an attractive rate to investigate. These are its
documented delivery intervals, not end-to-end latency guarantees or the
12,288-byte transfer size from gr-elad. See
[SDR Console receiver timing](https://www.sdr-radio.com/elad).

At 1.536 Msps, decimation by eight reaches the existing 192 kHz DSP window.
For arbitrary slices across the full capture, shift each selected frequency
region before decimation, then apply matched I/Q filtering. Decimating the
entire centered capture first cannot preserve demodulation access to the full
visible span. A first implementation can use one slice with explicit center
following; independent slices require the corresponding channelizer work.

### Transmit pipeline and alternatives

| Approach | Capability shape | Assessment |
|---|---|---|
| Radio-modulated ordinary USB audio | `hostModulates=false`, `takesTxAudioOverSeam=true` | Simpler fallback; Icom supplies a local architectural precedent, but radio DSP constrains exposed TX controls |
| Host-modulated IQ over USB Audio | `hostModulates=true`, `takesTxAudioOverSeam=true` | Preferred finished design for Aether DSP and filter control |

For host modulation, wrap generic WDSP in an ELAD-owned pipeline. Candidate
rates are 48→96→48 kHz, or 48→96→192 kHz followed by matched decimation to
48 kHz. Both require fresh spectral tests. SunSDR's final 39.0625 kHz stream
and HPSDR-specific I/Q transformations must not enter the ELAD output path.

Use a dedicated IQ audio output with exact channel/rate handling, explicit
device ownership and bounded queues. The ordinary
[speaker/microphone path](../../src/core/PortAudioAsioPath.h) contains gain,
gating and clock-matching behavior that is unsuitable for unchanged IQ reuse.
Prevent unintended channel mixing and audio effects; establish correct
handling of microphone/output clock drift and underruns.

Route UI, tune, CAT, TCI, digital audio and supported physical keying intent
through one ELAD controller. Derive entry/exit ordering from evidence rather
than transplanting SunSDR commands. Confirm mode, source, frequency and power
before admitting modulation. Prioritize unkey over routine polling, reject
unsafe changes while keyed, and never re-key automatically after reconnect.

## Feasibility gates and validation

| Gate | Required evidence | Current status |
|---|---|---|
| F0: USB access | Native x64 enumeration/open with a usable driver and unambiguous device association | Static driver evidence only |
| F1: Receive | Cold-start at a known rate; rate selection/confirmation; sustained IQ, correct tuning, amplitude and sideband | Manufacturer source inspected; hardware proof absent |
| F2: TX format | Confirmed source/IQ mode, channel order, scaling, carrier placement and clean boundaries | Other-application evidence; Aether/hardware proof absent |
| F3: Failure behavior | Measured response to IQ renewal expiry, process termination, audio underrun, each cable loss and suspend/resume | Unresolved |
| F4: Product integration | Certified modes/bands, split, meters, input handling, persistence and long-session stability | Not implemented |

F3 is load-bearing. An application cannot unkey through a disconnected CAT
cable. Establish radio-enforced cutoff or a credible independent mechanism
where software cleanup cannot operate; IQ-mode renewal alone is not evidence
of safe automatic unkey. A working carrier is insufficient to pass this gate.

Ordinary tests must use injected transports and audio sinks that cannot open
physical hardware. Cover malformed input, partial serial replies, timeout
handling, rollback at each transition, competing keying sources, queue bounds,
reconnect and shutdown. Use synthetic IQ/audio to test frequency/sideband,
filters, alias suppression, clipping and restart continuity.

Hardware TX checks require explicit operator action, a suitable dummy load,
minimum drive and independent frequency/power/spectrum observation. Verify
USB/LSB first, then other intended modes and CW/input combinations. Include
repeated keying, split/offset operation, source changes, failure injection and
RX restoration. Keep physical TX capability disabled until its acceptance
criteria pass; do not change any existing backend's capability for this work.

Register future tests in [tests/tests.cmake](../../tests/tests.cmake). Use
`rebuild-and-launch.ps1` with the existing build/deployment directories, confirm
changed translation units compile, run focused tests, then build the full app.
Shared changes must preserve existing radio families and pass the relevant
RX/audio/display/persistence regressions. This documentation change alone
does not require an application build.

## Work plan and estimate

These are planning allowances for one engineer familiar with the project and
with regular hardware access. They are conditional on resolving the USB/rate
and TX-contract questions; vendor response time can extend elapsed duration.

| Phase | Deliverable | Approximate effort |
|---|---|---|
| Feasibility | Known-rate x64 IQ acquisition, rate-control evidence, TX contract investigation | 3–5 days |
| Receive | Backend, tuning, demodulation, panafall, audio and reconnect | 1–2 weeks |
| Transmit | DSP, dedicated USB output, controller and initial modes | 1–2 weeks |
| Operating features | Split, meters, persistence, CAT/TCI and agreed CW/input behavior | 1–2 weeks |
| Hardening | RF measurements, fault matrix, long sessions and regression validation | 2–4 weeks |

Allow roughly **6–12 engineer-weeks** for dependable Windows RX/TX support if
the initial questions resolve. The short feasibility phase may identify
blockers rather than clear every gate; do not turn its time budget into a
claim that hardware behavior has been proven.

## Resuming this work

1. Re-read current project instructions and inspect changes since the baseline.
2. Record the physical DUO's firmware versions and desired first operating
   modes, receive span and input devices.
3. Resolve receive rate selection and the TX IQ/timeout contract from primary
   documentation, vendor clarification or explicitly authorized hardware tests.
4. Record each wire fact, source revision and evidence level in an ELAD protocol
   ledger before implementing physical control. Use fake transports first.
5. Review the proposed device identity, DSP ownership and platform interfaces
   as the implementation design, then execute the gated work packages.
6. Update this proposal with measured evidence and a dated decision to proceed,
   narrow scope or stop. Keep planned and hardware-verified capabilities distinct.

Research downloads were staged outside Git at
`C:/Users/k_kan/sdk/elad-research/`; the manual and extracted text were staged
in the local temporary directory. These are optional local aids, not portable
project dependencies. The primary links and pinned revisions above are the
durable source references. No firmware, drivers or downloaded binaries belong
in this documentation commit.
