# Selected upstream 26.9.3 trial

Fork build version: **26.9.3.1** (experimental; not an upstream release).

Integration branch: `integration/upstream-26.9.3-anan-g2`.
Fork baseline: `c0cbe5963103360de274406a957ea54692f6916d`.
Upstream release: `v26.9.3`, `7f2411f5c7fea110a232e3e9ce78c74250708f59`.
The original upstream base remains `586223dee0be201f8a4a2318562fe08e14e52b40`:
this is a selective backport, not a rebase onto the entire release.

The operator explicitly requires branch-only delivery until proven working.
That instruction overrides the generic fork delivery instruction to push main.
Do not merge or push these changes to `origin/main` as part of this trial.
The operator subsequently clarified that unavailable G2 hardware must **not**
block a later merge once the other changes and existing radio paths are
validated. Keep G2 explicitly experimental until its own hardware check. Its current
RX-only capability is inherited from upstream, not a fork policy; the operator
requests that any upstream-approved TX functionality be preserved.

## Included changes

| Upstream source | Integration |
| --- | --- |
| `b9e96a94` / #5567 | Spectrum/VFO nested-menu lifetime fixes and scoped widget owner |
| `9befcd24` / #5596 | Dialog lifetime audit fixes; relevant widgets adapted to our older interfaces |
| `933ee178` / #5424 | Shared Hl2Spectrum FFTW setup serialization; also used by SunSDR |
| `e6fa1c67` / #5557 | Correct full-width to GPU half-width conversion; retain fork's 2 px default; WAVE minimum 0.5 px |
| `92da7e1f` / #5364 | NR2 transient reset preserves learned noise floor at 24 kHz; retain full reset at 48 kHz after weak-signal regression found |
| `3b3312eb` / #5538 | UTC waterfall markers; per-pan interval and global line color/width controls |
| Appearance subset of `b8138b83` / #5595 | View → VFO Marker Size / Show VFO Filter Edges; preserve historical 3 px default and per-slice preferences |
| G2 receive tree through v26.9.3 | Separate `anang2` family; see [G2 provenance and limits](../anan/G2_INTEGRATION.md) |

The Tools-first menu reorganization, Runtime Monitor additions, maps/APRS,
other digital-mode fixes, engine-wide audio migration and TX coordinator
migration are not part of this first batch. Our VFO folding, guide colors and
widths, native audio routing, 7000DLE TX/diversity/PureSignal and SunSDR
protocol implementation are retained.

## NR2 rate qualification

The unmodified upstream warm reset passes its 24 kHz fixture. Extending that
fixture to the fork's native 48 kHz path exposed a weak-signal SNR regression
(approximately -0.38 dB improvement versus +5.65 dB with the old full reset
in the unchanged-level case). `resetAfterTransmit()` therefore retains the
noise estimate only at 24 kHz. Other rates preserve the existing full reset;
the test exercises weak-signal recovery at both rates. This trial does not
claim the NR2 warm-restart benefit on a 48 kHz output device.

## Verification record

Windows verification on 2026-09-17:

- Canonical focused builds and full `rebuild-and-launch.sh -NoLaunch` passed;
  changed translation units compiled and the executable was deployed. A final
  isolated GUI launch reported **26.9.3.1** through the automation bridge. The first
  full build hit MSVC C1001 in unchanged `MeterApplet.cpp`; the version-bump
  rebuild similarly hit unchanged `RttyDecoder.cpp`. Retrying compiles those
  files without a source workaround.
- 48 distinct focused/regression CTest cases exercised G2 codecs, capabilities,
  DSP handedness, settings, droop correction/calibration, shared P2 discovery,
  NR2 at 24/48 kHz, nested widget lifetimes, VFO defaults, FFT width, waterfall
  markers/settings, persistence, band state, existing ANAN and SunSDR RX/TX
  simulation. All have passing results. The combined 47-case run had one
  failure in the existing SunSDR VHF antenna assertion; its isolated rerun
  passed (35.80 s). That intermittent result is recorded, not treated as a
  clean combined-suite pass, and remains a pre-promotion investigation item.
- Engine boundary and test registration strict checks, generated theme seed
  check and hardcoded-color ratchet passed; no new hardcoded colors.
- Isolated RX-only Demo GUI: all five guide color pickers exercised (cancel,
  independent save, reset), global VFO defaults persisted, and 15-second UTC
  markers appeared at the expected times. Captured image visually inspected.
- Existing VFO fold/restore, width adjustment, folded-wheel protection and
  folded-state process restart passed. The old smoke script's subsequent
  two-slice step was refused by the Demo backend's existing one-slice limit;
  multi-slice hardware UI smoke remains pending.

All radio-facing automated tests used synthetic data or loopback fake radios.
The GUI used an isolated settings profile, Demo and `AETHER_AUTOMATION_NO_TX=1`.
Physical G2 testing is deferred at the operator's request and is not a merge
gate. Live RX smoke on SunSDR/7000DLE and validation of the other imported
changes remain promotion gates. G2 hardware acceptance is required only to
remove its experimental status.

## 26.9.3.2: ANAN saved-DIV / PureSignal recovery

The operator reported lost RX after stopping 2TONE with PS-A enabled. ATT
0→1→0 did not recover it; restarting or toggling DIV did. Saved DIV was enabled.
Inspection found that initial command state overwrote pre-connect diversity
configuration with DDC2-only RX. PS unkey subsequently enabled DDC0/1 whose RX
frequencies were still zero. Startup now includes the complete tuned diversity
pair and pair IQ establishes connection/liveness. The G2 backend is unchanged.

`anan_backend_test` reproduced four failures on the old implementation
(startup tuning, pair-only connection, and recovery after each of two PS
cycles). The fixed test passes (15.88 s), including post-unkey receive audio.
The protocol, client, TX stream, TX session and TX DSP tests also passed
(5/5, 14.17 s). All simulated radio traffic was loopback-only. Engine boundary
and test registration strict checks passed. MSVC C1001 in unchanged
`SunSdrTransport.cpp` required a build retry; no source workaround was applied.
The full canonical Windows application build and deployment passed for 26.9.3.2.

Hardware acceptance remains pending: start with DIV saved on, verify RX,
run PS-A/2TONE and stop it twice, and verify normal RX returns without a DIV
toggle or restart. Retained on the integration branch pending operator testing.

## 26.9.3.3: internal PWR/SWR with LP-500 disconnected

Operator confirmed 26.9.3.2 restored RX after PS-A/2TONE, then reported native
power low at both low and high settings. Read-only log/profile inspection found:
- 40 m native 109 W was remapped to 72 W above forward ADC 2874 (the highest
  saved anchor). Legacy watts were recorded before the detector scaling fix.
- `updateValueByName` truncated fractional watts through qint16: 0.8 -> 0,
  6.9 -> 6. Native floats now share the converted-value path with wire meters.
- Calibrated directional SWR was overwritten by the next native SWR sample.
- ANAN used forward detector coefficients for reflected power; Thetis specifies
  distinct reflected coefficients, including a separate 6 m divisor.

Raw ADC anchors now take precedence. Outside their measured range, native
watts are used without applying an obsolete watt correction. Drive calibration
and saved samples are preserved; no extrapolated drive or fabricated calibration.
Native estimates outside calibrated ranges still require reference comparison.

Regression evidence: old code failed the ADC-priority/fallback tests, calibrated
SWR ownership test, and both fractional-watt tests. Final calibration, meter model
and loopback ANAN backend suites passed 3/3 (16.20 s), including the previous RX
regression and distinct forward/reflected detector scaling. Strict engine-boundary
and test-registration checks passed. No physical radio was keyed by automation.

Hardware acceptance pending: compare internal readings to the LP-500 display
at low/middle/high power on the same band, same measurement mode and steady
carrier. Check SWR as well. Calibration coverage must span the desired measurement
range; a software estimate outside that range is not a calibrated reading.

The canonical full Windows build and deployment of 26.9.3.3 passed after
retrying MSVC C1001 in unchanged `AcomApplet.cpp` / `MeterSmoother.h`. No
compiler workaround or unrelated source change was made. The fix remains
on the separate integration branch; main was not modified.

## 26.9.3.4: ANAN detector interpolation

The operator's LP-500 49 W / app 55 W comparison confirmed the predicted
mid-curve error: 40 m's saved anchors jump from 9.2 to 73.2 W. The radio's
voltage detector needs sqrt(watts) interpolation, followed by squaring, rather
than linear watts. The new opt-in backend capability selects this for ANAN
forward and reflected telemetry only; other families, drive curves, saved
measurements and out-of-range fallback remain unchanged.

The old algorithm failed three new assertions: forward voltage interpolation,
reflected voltage interpolation, and the 40 m observation. Regression coverage
also preserves endpoints, refuses extrapolation and checks default interpolation
for other detector types. All testing uses synthetic data or loopback radios.
Hardware acceptance: reopen 26.9.3.4 and repeat the LP-500 comparison; the prior
55 W case should be close to 49 W. Additional power levels/bands still need
operator comparison; this does not claim accuracy outside the measured range.

Verification: the three focused suites (`tx_power_calibration_test`,
`meter_model_test`, `anan_backend_test`) passed 3/3 in 16.21 s. Strict engine
boundary and test registration checks passed. The complete canonical Windows
build and deployment of 26.9.3.4 passed without a retry. Hardware retest remains
pending; delivery is on the integration branch, with main unchanged.
