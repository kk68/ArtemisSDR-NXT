# ANAN-7000DLE (Protocol 2) implementation plan

Written 2026-09-11 from three research passes: the Aether seam map (SunSDR as
the newest family), the Orion MkII P2 gateware source, and the Zeus P2 client.
Wire facts live in `PROTOCOL_LEDGER.md`; this document is the *order of work*.

## 2026-09-17 implementation update

The 26.9.3.8 integration trial implements two receiver windows with four host
slices each. [MULTI_RX.md](MULTI_RX.md) is the current allocation, shared-front-end
boundary, usage and validation checklist. RX2 uses ADC0; independent ADC1 antenna
selection and more than two hardware windows remain deferred. The existing RX
thread processes each window's demodulators and one analyzer; no extra transport
thread is introduced. Hardware checks remain pending.

## 1. What is reused unchanged

| Layer | Reuse | Evidence |
|---|---|---|
| Receive DSP | `hl2::Hl2RxDsp` (WDSP demod, AGC, filters, shift, notches, NB, ANF, S-meter) | SunSDR already runs four instances at 192 kHz; `Hl2RxDsp.h:26-230` |
| Spectrum | `hl2::Hl2Spectrum` (FFTW, Hanning, DC removal) | SunSDR owns five; `Hl2Spectrum.h:20-45` |
| Receiver index table | `hl2::Hl2Receivers` shape (ddc → dsp channel → analyzer → UI number) | exactly the multi-DDC problem P2 has |
| TX level maths | `Hl2TxLevelPolicy.h` | pure functions |
| Radio seam | `IRadioBackend`, `RadioCapabilities`, `SliceDelta`, `RestoredRadioState`, `RadioStateMemory` | all capability-shaped, not family-shaped |
| Audio route | `ownsRxAudio()=true` → direct `audioFrameReady → AudioEngine` in `MainWindow::wireBackendSeam()`; the RadioModel relay stays non-audible | `MainWindow.cpp:6678-6716` |
| TX safety shape | the SunSDR serialized session controller pattern (`SunSdrTxSessionController.h`) and its non-network simulation transport | to be generalized or copied, see A4 |
| Metering/calibration | `MeterModel::updateCalibratedRadioTxReference`, `TxPowerCalibration*`, the LP-500 service | currently gated on `m_family == "sunsdr2dx"` in `RadioModel.cpp`; make family-agnostic |

**Not reusable:** `MetisClient`/`MetisProtocol` (Protocol 1 framing) and
`Hl2Backend` (Hermes-Lite register semantics). `Hl2TxDsp` is shaped for the
P1 wire; SunSDR's `SunSdrTxDsp` (WDSP TXA at 48/96/192 kHz) is the closer
starting point for the DUC.

## 2. New code, all under `src/core/backends/anan/`

- `AnanProtocol.{h,cpp}` — pure codecs: discovery request/reply, general,
  DDC-specific, DUC-specific, high-priority, DDC IQ decode (int24 BE → float),
  DUC IQ encode, mic decode, status decode, phase-word conversion, Alex word
  builders for the 7000DLE BPF table. No sockets. Test: `anan_protocol_test`.
- `AnanDiscovery.{h,cpp}` — per-interface broadcast + unicast probe on 1024,
  emits `RadioInfo{family="anan", model="ANAN-7000DLE", serial=MAC}`; refuses
  connect on status 0x03. Mirrors `SunSdrDiscovery`.
- `AnanClient.{h,cpp}` — the UDP client on a time-critical `anan-rx` thread:
  one bound socket (1025, ephemeral fallback), source-port demux, per-port
  sequence counters, 10 Hz high-priority keepalive with the watchdog armed,
  bring-up order General → DDC → DUC → HP(run). Owns nothing about DSP.
  Test: `anan_client_test` against a fake radio on localhost, as
  `sunsdr_backend_test` does.
- `AnanBackend.{h,cpp}` — the `IRadioBackend` implementor: slices ↔ DDCs,
  pan ↔ DDC centre, Alex/attenuator/antenna policy per band, capabilities,
  persistence, meters, TX session plan. Display FFT on an `anan-display`
  worker with the bounded queue SunSDR uses.
- `AnanTxDsp.{h,cpp}` (A4) — WDSP TXA at 192 kHz out, 240-sample packetizer,
  FIFO-modelled pacer on a `std::jthread`.
- `AnanTxSessionController` (A4) — either a generalized copy of the SunSDR
  controller or a shared base extracted from it. Intent sources: UI MOX,
  TUNE, CAT, TCI, hardware PTT (status packet bit), CW.

## 3. Registration checklist (one row per touch point, from the seam map)

`RadioModel::makeBackend` (`RadioModel.cpp:740`); `ConnectionPanel.h` family
constant and the six `ConnectionPanel.cpp` sites (normalizer, combo item,
manual validation, profile normalize, field enabling, connect-by-IP);
`MainWindow.h` discovery member and `MainWindow_Session.cpp` wiring;
`AutomationServer.cpp` `connect ip` family; `CMakeLists.txt` sources;
`tests/tests.cmake` targets; `AGENTS.md` family table row;
`tests/automation_connect_family_test.cpp`. The certification framework is
capability-gated and needs nothing.

## 4. Phases

### A0 — Documents (this commit)
README, this plan, protocol ledger, empty feature ledger.

### A1 — Transport, offline — DONE 2026-09-11
`AnanProtocol.{h,cpp}` (codec), `AnanDiscovery.{h,cpp}` and
`AnanClient.{h,cpp}` (ported from NereusSDR `P2RadioConnection`, see
`PROVENANCE.md`) with `anan_protocol_test` and `anan_client_test` against a
fake radio. Design decisions carried from NereusSDR's bench work: the general
packet alone feeds the watchdog on receive, the high-priority heartbeat runs
only while keyed (Thetis never polls on RX), relays are never hot-switched,
stop is a single run=0 frame. The DUC IQ stream is deliberately absent until
A4; whether the 2.2.3 gateware needs a silent DUC stream on receive is an
open wire question recorded in the ledger.

### A2 — First receive — DONE 2026-09-11 (live on the bench)
Two bench findings shaped the transport: both discovery sweeps must stop
while an ANAN streams (see the protocol ledger's two port-1024 rows).
`AnanBackend` on an `anan-rx` thread owning `AnanClient`; capabilities,
`makeBackend("anan")`, ConnectionPanel family (picker, profile, connect by
IP), MainWindow discovery wiring, automation `connect ip ... anan`, settings
scope on the MAC. `anan_backend_test` drives it against the fake radio.
Deferred to A3: pan zoom (bandwidth fixed at 192 kHz), sample-rate switching,
TNFs, RX2, 6 m preamp. Original scope statement follows.
RX1 on DDC2 at 192 kHz into one `Hl2RxDsp`; spectrum + waterfall; audio;
S-meter (pre-AGC WDSP peak, with the same calibrated-trim shape SunSDR uses);
Alex RX word + preamp + ADC0 attenuator per band from the 7000DLE table;
RX antenna selection; band change re-sends the Alex words; persistence of
frequency, mode, filter, AGC, attenuator, antenna per band. Capabilities:
`maxSlices=2`, `maxPanadapters=2`, `sampleRatesHz={48k..1536k}`,
`tuningMaxHz=61.44e6`, `hostModulates=true`, `hasHostNoiseBlanker`,
`hasHostAutoNotch`, `maxNotchFilters=1024`, `canTransmit=false`.
Exit: operator hears 40 m LSB on the antenna, band changes select the right
BPF (no "all RF gone" symptom), attenuator audibly steps, disconnect drops
`run` and the radio answers discovery as idle again.

### A3 — Receive completeness — in progress
Sample-rate switching and display zoom landed 2026-09-11 (see the feature
ledger). Remaining: RX2 on DDC3 (ADC0 default) as a second panadapter;
notches, NB, ANF, CPAN shift; ADC overload bit surfaced as a warning; drop
counter in link stats. Exit: feature ledger rows Done with tests.

### A4 — Transmit (T0–T3 offline, T4 live) — DONE; TX implemented, tested, and functional
Landed offline on 2026-09-14: `AnanTxStream` (packetizer, pacer, codec),
`AnanTxDsp` (WDSP TXA at 192 kHz), `AnanTxSessionController` (intents,
rollback, transport gate) and the backend's seam verbs, per-band setpoint
persistence and PA bridge telemetry (`AnanBackend_Tx.cpp`). T2's simulation
backend family was not built: the fake radio in `anan_backend_test` drives
the real backend and client on localhost instead and checks the wire. T4
completed on the operator's bench per `TX4_READINESS.md`; TX is enabled on the
physical backend (`canTransmit = true`). Original
scope statement follows.
T0 codecs and pacer proven by loopback timing (800 packets/s ± jitter budget,
no bursts). T1 session controller with intents and rollback, simulation
transport not network-capable. T2 `AnanTxSimulationBackend` family
`anan-tx-sim` driven through UI/CAT/TCI seams. T3 verification document.
T4: `TX4_READINESS.md` first (dummy load, LP-500 in line, minimum drive,
abort procedure), then live TUNE at drive 10, PTT via HP `[4]` bit1, PA
enable general `[58]`, Alex TX word with ANT and T/R, then MOX with the PC
microphone. Forward/reverse from the status packet through the 7000DLE bridge
constants, then the LP-500 calibration workflow once `TxPowerCalibration` is
made family-agnostic. Exit: LP-500 and Aether agree within the calibration
tolerance; no keying path bypasses the controller.

### A5 — CW
FPGA keyer via the DUC packet (mode bits, speed, weight, sidetone, hang,
break-in); CWX from the host through HP `[5]`; sidetone monitor. Exit: paddles
and host keying both produce clean CW on the dummy load.

### A6 — Later
PureSignal (DDC0/1 sync, WDSP `calcc.c` is vendored), radio microphone from
the 1026 stream, speaker audio to 1028, wideband on 1027+adc, diversity on
ADC1, EER.

## 5. Safety gates

- Simulation/fake-radio transports are never network-capable; the physical
  backend publishes TX (`canTransmit = true`) with the serialized controller
  as the only keying path (the experimental G2 variant remains
  `canTransmit = false`).
- The watchdog is always armed; the client never runs without keepalive.
- Connect refuses a radio reporting 0x03; nothing may ever send Alex words to
  a radio another controller owns.
- Alex relay words are never changed while keyed.
- TUNE/MOX state is never persisted or restored.
- `AETHER_AUTOMATION_ALLOW_TX` gates every automation keying path.

## 6. Effort, roughly

Zeus's P2 client is ~4,300 lines of C# for transport alone. Expect: A1 about
2,000 lines with tests; A2 about 2,500 (backend, capabilities, UI touch
points); A3 about 800; A4 about 3,000 including the controller and simulation
backend; A5 about 500. A first live receive is reachable after A1+A2.

## 7. Open questions for the operator

1. ~~Firmware version~~ — answered: `Metis_Orion_MkIII_Protocol_2_v2.1.26c`
   (7000DLE MkII board, TAPR "Orion MkIII" revision). The client must work on
   2.1.x: default ports only, no discovery reply while running, no keyout
   bit, no ADC max-magnitude fields, and the TX antenna set in the RX0 Alex
   word before PTT. Updating to 2.2.10 later is a separate operator decision.
   Still open: DHCP or fixed address.
2. Antenna ports in use and whether PureSignal matters for the first release.
3. Whether the SunSDR-only "no packet capture" rule should be relaxed for this
   family (the README records the proposal: our own openHPSDR radio's traffic
   is a clean-room input under Principle IV).
