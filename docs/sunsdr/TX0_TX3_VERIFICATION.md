# TX0–TX3 offline verification matrix

Last updated: 2026-08-27. This matrix records the TX0–TX3 offline gate, taken
while the physical `sunsdr2dx` backend still had `canTransmit=false` with a
no-op `setKeying()`. Physical TX is since implemented, tested, and functional
(`canTransmit = true`); see `TX4_READINESS.md` and the feature ledger.

| Requirement | Evidence | Status |
|---|---|---|
| Encoder boundaries and invalid inputs | `sunsdr_tx_protocol_test`: MOX, displayed-carrier `0x09`, antenna selectors, CONFIG_BLOCK, CRC, drive endpoints, PA, hardware-PTT masks, NaN/infinity/overflow rejection | Pass |
| Exact entry/exit order | `sunsdr_tx_session_test`: ordered opcodes and complete RX restore bundle | Pass |
| Rollback after every entry step | Failure injection at all seven entry writes plus runtime prepare/readiness/admission failures | Pass |
| Repeated stop and failure cleanup | Idempotent stop plus disconnect, timeout, audio loss, underrun, shutdown hooks; every path attempts MOX-off | Pass |
| Multiple TX owners | UI, TUNE, CAT, TCI, hardware PTT, digital audio, and CW occupy independent controller slots | Pass |
| TUNE↔MOX | Both handoff directions remain keyed; tune/voice drive changes are controller-owned `0x17` writes | Pass |
| Frequency isolation | Split/RIT/XIT-style test uses displayed TX carrier while retaining distinct RX primary/companion restore values | Pass |
| Antenna mapping | A2, A3, and direct-DAC TX encodings use a TX-only enum; RX selector value 3 cannot enter the TX encoder | Pass |
| Drive | UI percent clamps to 0–100 and maps linearly to raw 0–255; 37%→94 test; active TX is absent from persistence | Pass offline; watts calibration is TX4 |
| Packet format | 1210 bytes; `0xfffd`; 200 complex samples; Q-first signed-24; sequence/reset and RX-idle zeroization | Pass |
| Rate conversion and pacing | 192 kHz→39,062.5 Hz one-second count, 5.12 ms steady-clock deadlines, bounded FIFO/counters | Pass |
| Anti-alias and clipping | 257-tap filter, >45 dB alias rejection, filter-aware cutoff, phase continuity, soft limiter before quantization | Pass |
| WDSP architecture | 64 input, 4096 DSP, 256 output; 48/96/192 kHz; equal mic lanes; synchronous full-channel flush; CFIR/ALC/leveler configured and EQ/CFC/CTCSS explicitly bypassed. (DSP block lowered to 1024 in 26.9.3.14 for latency; WDSP keeps the TX filters at 2048 taps, so the filter checks below are unchanged.) | Pass |
| Modes and spectra | USB/LSB >93 dB measured mirror suppression; DIGU/DIGL handedness; DSB and AM symmetry; AM carrier; NFM 5 kHz config/filtered spectrum; CW shaped zero-offset carrier in simulation | Pass in canonical Qt 6/MSVC test |
| Audio pacing/loss | Host 48 kHz audio feeds 64-frame blocks; steady-clock sink detects underrun; no-audio/error paths unkey | Pass |
| Monitor and meters | Scaled host monitor frames plus `TX:MIC` and `TX:IQPEAK` normalized meters | Pass |
| Per-band safe state | Drive, tune drive, TX filter, mic gain, monitor, processor, TX antenna, external-PA preference persist per band | Pass |
| No active restore | Serialized JSON contains no MOX, TUNE, transmitting, controller intent, or session state | Pass |
| Offline simulation isolation | `sunsdr-tx-sim` transport reports `isNetworkCapable=false`; controller rejects network-capable transports; bounded memory sink | Pass |
| Post-session stability | Repeated sessions, band changes, CW/tune/voice transitions, all injected failures, disconnect, and subsequent reconnect/control operations remain usable | Pass offline |
| Repository checks | Strict test registration and strict EB1/EB2/EB3 boundary checks | Pass; only tracked legacy warnings |
| Canonical Windows focused/full build | All five `sunsdr_tx_*` targets and `sunsdr_backend_test` compile and execute successfully; complete `AetherSDR` target compiles and deploys with Qt 6.11.1/MSVC 19.44 | Pass |

## Build notes

An initial diagnostic Qt 5 harness found an abstract backend method,
complex-frequency handedness, and NFM-filtering defects. The subsequent
canonical Qt 6/MSVC build found and fixed a Qt `emit` macro collision and a GUI
namespace error. The RX backend test's WFM assertion was also made deterministic
by waiting for the preceding asynchronous return-to-centre command pair. The
post-fix canonical matrix and complete application build pass.
