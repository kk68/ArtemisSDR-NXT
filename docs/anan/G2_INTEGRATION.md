# ANAN-G2 integration branch

Date: 2026-09-17. Branch: `integration/upstream-26.9.3-anan-g2`.
**Experimental, receive-only; local G2 hardware validation is pending.** The
operator requested that this integration stay off `main` until proven working.
The existing `anan` family remains the ANAN-7000DLE implementation.

## Source and scope

The G2 implementation is derived from GPL-3.0 ArtemisSDR-NXT release
[`v26.9.3`](https://github.com/aethersdr/AetherSDR/tree/v26.9.3/src/core/backends/anan),
commit `7f2411f5c7fea110a232e3e9ce78c74250708f59`. Its original protocol
citations, implementation comments, and tests are retained. Upstream's approved
[design record](https://github.com/aethersdr/AetherSDR/blob/v26.9.3/docs/architecture/anan-p2-backend-design.md)
identifies the public openHPSDR Ethernet Protocol v4.4 specification and
open-source Saturn `p2app`/gateware as authorities. No proprietary binary or
packet capture was used for this integration.

Imported inventory under `src/core/backends/anan/g2/`:

- `AnanBackend.*`: receive lifecycle, mode/filter/AGC, tuning and live DDC rates.
- `P2Protocol.*`, `P2Client.*`: Protocol 2 codecs, receive transport,
  multi-DDC packet encoding and source-port demultiplexing.
- `AnanRxDsp.*`, `AnanSpectrum.*`: WDSP receive and spectrum processing.
- `AnanSettings.*`: startup ADC/rate configuration.
- `AnanDroopCorrection.*`, `AnanDroopCalibrator.*`: measured DDC response
  correction, sweep lifecycle, per-radio tables.
- Six upstream `tests/anan_*` sources, renamed `tests/anang2_*` to coexist
  with the independent 7000DLE tests.

The three files touched by upstream's PCM-interface migration
(`AnanBackend.cpp`, `AnanRxDsp.cpp`, `AnanRxDsp.h`) use their `21f01a57^`
versions. The other imported G2 files are identical between that snapshot and
v26.9.3 before the adaptations below. This preserves the complete release G2
receive functionality through our existing 24 kHz stereo audio seam without
importing the unrelated engine-wide typed PCM migration.

## Fork adaptations

- Separate `anang2` family, C++ namespace, pan ID, extension namespace,
  log categories and `AnanG2` settings root prevent collision with `anan`.
- The shared P2 discovery socket identifies Saturn board `0x0a` as ANAN-G2.
  Orion `0x05` still selects the 7000DLE implementation. G2 gateware versions
  remain integers; byte 23 is not presented as an Orion beta version.
- Connect by IP offers **ANAN-G2 (experimental, RX only)**; saved routed
  profiles preserve that family. Radio Setup → RX exposes startup rate, ADC,
  dither, randomization, filter bypass, and the droop calibration workflow.
- G2 capabilities are expressed through the fork's existing interface. Newer
  upstream headless capability records were not imported. `canTransmit=false`;
  the G2 packet builder has no keying parameter or DUC transmission path.
- Unsupported DDC rates/ADC selections are rejected before socket creation;
  malformed persisted rates fall back to 48 ksample/s. Receive datagrams must
  come from the selected host as well as a valid DDC source port.
- FFTW plan creation/destruction shares WDSP's setup lock.

## Transmit scope is inherited from upstream

The operator explicitly requests preserving any upstream-approved G2 TX
support, without a fork-imposed RX-only restriction. Rechecked 2026-09-17:
latest release v26.9.3 and upstream main
[`57b80ed421bfb05db1ed7c225b9f926f07ee5d02`](https://github.com/aethersdr/AetherSDR/blob/57b80ed421bfb05db1ed7c225b9f926f07ee5d02/src/core/backends/anan/AnanBackend.cpp#L443)
both set `canTransmit=false`; `setKeying()` is a no-op and P2Client has no
PTT/DUC transmit path. This import preserves that implementation unchanged.
RX-only is a description of current upstream capability, **not** a permanent
fork policy or a hardware-availability gate. A subsequent upstream TX import
must retain its approved functionality and accompanying tests.

## What is supported, and what is not

One active receiver/DDC0 and one panadapter, PC audio, mode/filter/AGC, tuning,
48/96/192/384/768/1536 ksample/s rate changes and measured droop correction.
The codec can encode multiple DDCs, but the backend still activates only one.

No G2 transmit, PureSignal, diversity, radio microphone/speaker, or claimed
calibrated dBm/S-meter. Those features in the independent 7000DLE backend do
not imply G2 support. G2 operating frequency/mode/band state is not restored;
startup ADC/rate preferences and per-radio droop tables are persistent.

The imported spectrum scale is not independently calibrated in this fork.
Do not use its absolute readings as calibrated signal measurements.

## Validation and promotion

Offline test results and the full application build are recorded in
[`UPSTREAM_26_9_3_TRIAL.md`](../sunsdr/UPSTREAM_26_9_3_TRIAL.md).
G2 hardware availability is not a merge gate: the operator permits a later
merge once the other changes and existing radio paths work. G2 stays
experimental/RX-only after such a merge. To qualify G2 itself, an operator
with hardware must check:

1. Discovery and manual IP select G2; MOX/TUNE remain unavailable.
2. Connect/reconnect and five-minute PC-audio receive stability.
3. USB/LSB/CW/AM/FM and representative filter/AGC settings.
4. All six rates, repeated pan/zoom and tuning, disconnect during rate change.
5. ADC options after reconnect and terminated-input droop sweep/apply/restart.
Separately, SunSDR and 7000DLE RX smoke, per-band restoration and display
checks remain required before promoting the shared changes.

No live G2 success is claimed. The operator chose a later hardware check.
