# ANAN-7000DLE feature ledger

Last updated: 2026-09-17. Phase letters refer to `IMPLEMENTATION_PLAN.md`.
Work lands on branch `feature/anan-p2` until A2 reaches a live receive.

**Done** means implemented and covered by tests or documented live use.
**Partial** means useful with a known gap. **Planned** means not product-enabled.

## Hosted VST plug-in chains (26.9.3.10)

Shared with SunSDR/HL2: see `docs/sunsdr/FEATURE_LEDGER.md`. The ANAN's TX
mic audio and RX speaker audio pass through the same client chains; nothing on
the wire changes.

## Host TX profiles (26.9.3.9)

Shared with SunSDR/HL2: see `docs/sunsdr/FEATURE_LEDGER.md`. On the ANAN the
profile's filter, mic, processor and monitor values reach `AnanBackend` through
the existing seam setters and its per-band `txSetpoints` follow the active
profile; drive and tune power remain per band. No wire change.

## Multiple receivers (26.9.3.8, private integration branch)

Implemented for offline validation: two ADC0 receiver windows, four independently
controlled host WDSP slices per window (eight total). DDC2/DDC3 allocation survives
PureSignal/DIV transitions; TX follows the explicitly selected slice. The shared
antenna/filter/attenuator path is retained, with receive BPF bypass for windows
on different filter bands. `AnanBackend_Rx.cpp` owns the added slice DSP/state,
audio mixing, lifecycle and versioned persistence. The shared RadioModel create
path now translates model pan IDs back to backend IDs; RadioStateMemory admits
the new `multiRx` document. HL2/SunSDR keep analyzer processing enabled by default.
See [usage, limits and hardware checklist](MULTI_RX.md). G2 is unchanged.

## Floor-relative panadapter colours (26.9.3.7, private integration branch)

Implemented offline: **Display → Heat Floor ± dB Colors…** edits signed dB
stops with Auto/Manual/Absolute anchors, live reference capture, a cross-radio
favourite, and per-band/radio persistence and display cloning. Existing palettes
migrate as Absolute. Both CPU and GPU use the same effective stops. RX samples,
audio, gain and wire protocols are unchanged. Shared display/settings code is the
upstream conflict surface. Focused math, editor and band-state tests pass; live
RX visual comparison remains pending. See the [implementation and RX checklist](../architecture/panadapter-heat-map-floor-anchor.md).

## Connection and wire protocol

| Feature | Status | Owner / notes |
|---|---|---|
| LAN discovery (port 1024, board 0x05) | Done (live 2026-09-11) | `AnanDiscovery.*`: per-interface broadcast sweep and unicast `probe()`, emits `RadioInfo{family="anan", serial=MAC, version="2.2.3", inUse = status 0x03}`. `anan_client_test` covers the reply parse and the in-use transition against a fake radio. Picker/connect wiring is A2. |
| Connect by IP | Implemented (A2, offline) | `ConnectionPanel::prepareAnanEndpoint`: trusts the address like the SunSDR bridge path, synthetic identity `anan-ip:<ip>`; family `anan` in the picker combo, profile normaliser and automation `connect ip`. LAN discovery carries the MAC identity on the normal path. Live check pending. |
| Packet codecs (General, DDC, DUC, High-Priority, DDC IQ, mic, status, DUC IQ), Alex words and filter map, DDC assignment | Implemented (A1, offline) | `src/core/backends/anan/AnanProtocol.{h,cpp}` ported from NereusSDR `P2CodecOrionMkII` / `AlexFilterMap` / `P2RadioConnection` decoders (see `PROVENANCE.md`); `anan_protocol_test` byte-locks every packet against the cited Thetis lines, the MkII relay split (#257) and the PureSignal/diversity DDC pairing. No socket, no radio touched. Upstream conflict risk: none (new directory plus two build-list lines). |
| UDP client | Implemented (A1, offline) | `AnanClient.*`: one socket (1025 or ephemeral), source-port demux, per-port sequence counters, Thetis SendStart order (General, Rx, Tx, High-priority with run=1), 500 ms general keepalive feeding the 2 s watchdog, 100 ms high-priority heartbeat only while keyed plus a 1 s unkey grace, relay changes deferred while keyed, Thetis-faithful stop (one run=0 frame after a quiesce), 2 s connect watchdog, DDC/status/mic decode with sequence-gap counting (every DDC frame, the PureSignal/diversity pair included; a (re)enabled DDC starts a fresh count because the radio's counter never stops), synchronous IQ handler for the DSP above. `anan_client_test` proves all of it against a fake radio on 127.0.0.1 (ephemeral ports; hardware unreachable). Thread placement is the backend's job (A2). Not yet: DUC IQ stream, wideband, PureSignal pairing. |

## Receiver and DSP

| Feature | Status | Owner / notes |
|---|---|---|
| RX1 on DDC2, 192 kHz, host WDSP chain | Implemented (A2, offline) | `AnanBackend`: `AnanClient` on the time-critical `anan-rx` thread hands DDC2 samples to one `hl2::Hl2RxDsp` (192 kHz in, 24 kHz audio, blocking output, 4096-point analyzer at the pan FPS). Edge-follow tuning: shift inside the 192 kHz window, recentre the DDC beyond ±84 kHz. `anan_backend_test` covers start, first-frame promotion, both tuning cases and the run=0 stop. **Live-verified 2026-09-11 on the 7000DLE MkII (FW 2.2.3), 40 m LSB: continuous audio after the two discovery fixes, signals at true frequencies, S-meter −60 dBm = S9+13 on a marker reading −60.** Known: the outer ~6% of the 192 kHz window shows the DDC filter roll-off/alias region as raised edges; A3 trims the display to the flat ±80 kHz. |
| Spectrum/waterfall, S-meter, audio to AudioEngine | Done (live 2026-09-11; dBm scale plausible, not yet checked against a generator) | Spectrum on Thetis' PANADAPTER scale since 2026-09-14: noise density (dBm/Hz, Thetis `SetDisplayNormOneHz(true)`) + the display offset 5.259 (Thetis `RXDisplayCalbrationOffsetDefaults`, Lyra-SDR-cpp `rxDisplayOffset`) − Hl2Spectrum's 6.02 dB convention + engaged attenuation + operator trim, so the floor reads the same at every DDC rate and matches Thetis on the same antenna (bench: Thetis −124 on ANT2, the old per-bin scale read −92.9). S-meter keeps the meter offset 4.841644 + attenuation + trim (identical to Thetis and Lyra), waterfall rows derived by the model; S-meter pre-AGC peak smoothed and published at 10 Hz as `SLC:LEVEL`; audio `ownsRxAudio()=true` on the direct seam route with mute/gain/pan. The dBm scale is Thetis' convention and **must be checked against a known-level source**. |
| Alex RX filter/preamp/antenna, ADC0 step attenuator | Implemented (A2, offline) | MkII band-pass preselector on every tune (`alex::computeBpf1`), receive low-pass while unkeyed, TX low-pass from the slice frequency; RX antennas ANT1-3 plus EXT1/EXT2/XVTR through the RX-only mux with the bypass-out relay (bit 14 on this board); TX antenna ANT1-3; 0..31 dB ADC0 step attenuator as the pan attenuator (S-meter compensated). No 6 m preamp control yet. Persisted per radio under `rfGain`. |
| Sample rates 48/96/192/384 kHz and display zoom | Implemented (A3, offline) | A pan bandwidth request picks the smallest DDC rate whose flat region (85 % of the rate) covers it, rebuilds the WDSP chain live and re-sends the Rx-specific packet with the new kHz value (Thetis/NereusSDR do the same while running); the display is a slice of the analyzer trimmed to the flat region and centred on the viewport, so the edge horns seen on the bench are gone; edge-follow tuning uses the flat width. Rate and span persist under SpanRate. 768/1536 kHz exist in the gateware but are not offered until the host chain is budgeted for them. `anan_backend_test` covers 300 kHz -> 384 kHz and back to 192 kHz on the wire. **Live check pending.** |
| RX2 (DDC3), four slices per window | Implemented (26.9.3.8, hardware check pending) | Two ADC0 windows, eight host slices; `AnanBackend_Rx.cpp`, `anan_backend_test`, `radio_state_memory_test`. See [MULTI_RX.md](MULTI_RX.md). |
| AUTO AGC threshold | Implemented (A3) | The client-side AUTO threshold loop (visual noise floor + margin, integer hysteresis) and its Radio Setup group were gated on the SunSDR family name; both now key off the new `RadioCapabilities::hasHostAutoAgcThreshold`, which SunSDR and ANAN declare. Live check pending. |
| TX capture survives an RX audio restart | Fixed 26.9.3.27 (2026-09-30); live-confirmed on SunSDR, ANAN on-air check pending | Shared `AudioEngine` fault found on the SunSDR and open on this backend too: `AnanBackend` stops feeding receive audio for the whole over, the #1411 liveness watchdog (live on the PortAudio path since 26.9.3.12) counted that 15 s gap as a dead backend and restarted the persistent duplex stream, which on PortAudio is also the microphone; capture is armed once at connect, so every later key was silent until restart. The watchdog now holds its clock while `m_transmitting`/`m_radioTransmitting` is set, and a PortAudio RX restart re-arms the capture through `startTxStream()` (`m_asioTxRearmPending`). See the SunSDR ledger for the log evidence. No wire change. |
| Slice audio level (AF), per band | Implemented (offline) | Since 26.9.3.26 (2026-09-28) the primary slice's audio level is remembered per band (`rx1Audio.gainBands`, `txBandKeyForHz` → gain 0..1): `AnanBackend::applyAudioBand` stores the level of the band being left, recalls the level of the band being entered and reports it in the slice delta. A band never visited inherits the arriving level. Pan, mute and the extra receivers' levels stay per slice. Tests: `anan_backend_test` (40 m / 20 m recall, persistence, restore). |
| Squelch (SQL), per band | Implemented (offline) | Same host WDSP gates as SunSDR since 26.9.3.25 (2026-09-28): `fmsq` in NFM, `amsq` elsewhere, through `Hl2RxDsp::setSquelch`; before that `setSliceSquelch` was never overridden and the SQL button did nothing. The primary slice's enable and threshold persist PER BAND under `rxDsp.squelchBands` (`txBandKeyForHz` → `{on, level}`), a band never touched is off, and every tune that crosses a band re-applies and reports that band's memory. The threshold sits on the S-meter's dBm scale: `refreshSquelchReferences()` hands each receive DSP the same calibration + engaged attenuation + per band/antenna trim the meter adds (re-run from `refreshMeterTrim()` and `applyAttenuatorLevel()`). Extra receivers (multi-RX) carry their own per-slice `sql`/`sqlLevel` in the extra-receiver config, like their NR/NB. Tests: `wdsp_channel_test`, `anan_backend_test` (enable/persist under the band, 20 m does not inherit 40 m, recall, disable). Live 6 m / 2 m check pending. |
| NB, ANF, neural NR | Implemented (A2/A3, offline) | Host WDSP stages through `Hl2RxDsp`: impulse noise blanker and automatic notch (A2), and since 2026-09-14 WDSP 2.10's neural noise reducer (NNR) through ADSP → NNR, its level driving the net's mask floor. The NNR model (small/large) and the placement of the noise stages (ANF and NNR before or after the AGC) are radio-level preferences in Radio Setup → Host Noise Reduction, persisted under `rxDsp` (`noiseReduction`, `noiseReductionLevel`, `nnrModel`, `noiseStagesAfterAgc`) and set live through the `anan.nnrModel` / `anan.noiseStagesAfterAgc` extension verbs. Tests: `wdsp_channel_test` (NNR reduction, tone retention, model and placement switching), `anan_backend_test` (persistence and verbs). Live 40 m listening check pending. Manual TNFs: next row. |
| Manual tracking notch filters (TNF) | Implemented (2026-11-04, offline) | The panadapter's right-click "Add TNF" entry and the `+TNF` button were absent on this backend because `capabilities().maxNotchFilters` was the A3 placeholder 0 (the gate is `SpectrumWidget::setNotchCapabilities` / `SpectrumOverlayMenu::setNotchesSupported`). Now the SunSDR implementation over the same `Hl2RxDsp`: `createNotch` / `setNotch` / `removeNotch` / `setNotchesEnabled` keep one record list whose index is the WDSP notch index on every receiver, and every edit reaches all eight DSPs (open or not) so a slice opened later replays the same set from its mirror on `configure()`. Each DSP's notch reference is its window's DDC centre, refreshed with the shifts in `refreshReceiverShifts`. Remembered per radio (same day, both this backend and the SunSDR): the set is saved under `rxDsp.notches` (`[{centerHz, widthHz, active}]`, gated by the RxDsp domain in `RadioStateMemory`) on every create/move/remove, restored by `applyRestoredState` into every DSP's mirror before the connect, and reported again through `notchChanged` at the end of `publishInitialState` because RadioModel drops its TnfModel on disconnect. Upstream's HL2 path kept notches session-only ("nowhere in an HL2 for a permanent notch to persist"); this fork has the per-radio store, so a notch now survives a restart like the squelch and AF bands. Ids never recycle. Declares 1024 notches, no depth, width `Hl2RxDsp::kMinNotchWidthHz`..6000 Hz. Tests: `anan_backend_test` (`tnf:` and `tnf persist:` groups), `sunsdr_backend_test` (TNF restore). Live on-air check pending. |
| ADC overload badge, auto-attenuation, 6 m preamp | Implemented (A3, offline, 2026-09-14) | `StepAttenuatorController` (family-agnostic, Thetis hysteresis counter + Classic bump/undo, NereusSDR-style Adaptive attack/hold/decay with per-band memory) ticked at 200 ms in `AnanBackend`; fed by the status packet's ADC0 bit and the DSP's full-scale sample count. OVL badge in RX Controls (yellow recent / red sustained) through `RadioDelta::adcOverload`. Radio Setup → Step Attenuator: Off / Classic / Adaptive and the hold time, persisted under `rfGain` (`autoAttMode`, `autoAttHoldSeconds`, `autoAttBands`), verbs `anan.autoAttMode` / `anan.autoAttHoldSeconds`. Never moves while keyed. Preamp row now offers OFF/ON for the Alex 6 m preamp bit (`rfGain.preamp`). Tests: `step_attenuator_controller_test`, `anan_backend_test` (status-bit overload → red → bump → undo, keyed hold-off, preamp bit). |
| Operating-state persistence | Implemented (A2, offline) | Frequency, mode, passband, AGC, attenuator, antennas, tuning step, pan dBm range, meter trim, slice audio gain/pan/mute (`rx1Audio`, the SunSDR shape), ANF, NB and NNR through `RadioStateMemory` (domains Tuning/Passband/SpanRate/RfGain/Agc/RxDsp), scoped by the discovered MAC. Per-band recall is A3. |

## Transmit

| Feature | Status | Owner / notes |
|---|---|---|
| T0 DUC stream: packetizer, pacer, wire codec | Implemented (A4, offline, 2026-09-14) | `AnanTxStream.*`: 256-sample TXA blocks regrouped into 240-sample packets, deadline pacer at 1.25 ms with silence on underrun, int24 encoding through `encodeDucIqPacket`. `anan_tx_stream_test` holds 800 packets/s for one second on the wall clock with no burst larger than four packets. |
| T0 host modulator | Implemented (A4, offline) | `AnanTxDsp.*`: WDSP TXA, 48 kHz mono mic in (64-sample blocks), 96 kHz DSP, 192 kHz IQ out, the SunSDR input peak guard. `anan_tx_dsp_test`: USB/LSB sideband placement (opposite sideband >40 dB down), never over full scale, session discipline, mode parsing. |
| T1 serialized session controller | Implemented (A4, offline) | `AnanTxSessionController.*`: intents (UI MOX, TUNE, CAT, TCI, hardware PTT, digital audio, CW), Preparing → Armed → Transmitting, rollback on every failure and fault hook, network/offline transport gate. Control order: DUC frequency, drive, PA enable, silence on 1029, PTT, admit modulation; unkey: silence, PTT off, PA off, stream stop. `anan_tx_session_test`. |
| T2 simulation backend family | Not built | Deliberate deviation from the plan: the fake radio in `anan_backend_test` exercises the real backend's keying through the real client on localhost instead (PTT bit, drive byte, PA enable, Alex T/R, DUC rate, carrier content, modulation after PC audio, unkey). |
| TX monitor (MON) | Implemented 2026-09-23 / offline verified; live on-air check pending | `AnanTxDsp` owns a `TxMonitorTap` (`src/core/dsp/`), the ArtemisSDR-Next MON loopback: the 192 kHz TXA output IQ, after every TX stage, is demodulated per mode (real lane SSB/CW/DIG/DSB, envelope AM, phase derivative NFM), decimated 8:1 to 24 kHz, DC-blocked, scaled by the level and emitted on `audioFrameReady` in 10 ms blocks — from the GUI thread for voice and from the pacer thread for a two-tone TUNE, which is therefore audible too. The receiver keeps running while keyed, so `handleAudio()` stops emitting its silenced frames while `m_txMonitorOn` is set; otherwise the two producers interleave on the bus and the monitor plays time-stretched. `AudioEngine::setTxMonitorRouting` keeps the duplex ASIO output open through TX and stops Stream Out mirroring the speaker feed while it is the monitor. Tests: `tx_monitor_tap_test`. |
| Backend TX seam verbs and setpoints | Implemented (A4, offline) | `AnanBackend_Tx.cpp`: `setKeying` (both variants), `setTune`, `setTunePower`, `setTxPower` (live drive update while keyed), `setTxFilter`, `setMicGain`, `setTxMonitor`, `setSpeechProcessor`, `submitTxAudio` (24 kHz seam → 48 kHz TXA). RF power, tune power, mic gain, TX filter, monitor and processor persist per band under `txSetpoints` (the SunSDR shape) and follow band changes. `canTransmit=true`, `hasTxFilterControls=true`. RX audio is silenced while keyed; the spectrum keeps running. |
| T4 live dummy-load certification with LP-500 | Pending operator | `TX4_READINESS.md` written 2026-09-14; nothing has been keyed live yet. |
| TX power calibration (LP-500 workflow) | Implemented (offline, 2026-09-14); curves to be recorded | The Power Calibration page and the watts→drive mapping are now gated on `hasHostTxDriveCalibration` (namespace `anan`) instead of the SunSDR family name. `RadioModel::calibratedPowerDrive` maps the RF/Tune setpoint through this radio's own `TxPowerCalibrationStore` curves (scoped by MAC; the SunSDR's curves are untouched) and hands the result to the backend as `anan.txHardwareDrivePercent` / `anan.tuneHardwareDrivePercent`, which set the drive byte, live while keyed. TX:FWDADC/REVADC/FWDPWR pass through the same curve to the meters. Base (2026-09-15): Thetis' per-band PA gain model (`src/core/AnanPaGainModel`, `docs/anan/TX_POWER_MODEL.md`): an unmeasured band runs on the 7000DLE gain table shifted by the mean offset this radio's calibrated bands measured; a measured band runs on its curve and, above its top point, on the square law from that point; requests cap at Thetis' 75 W on 12/10/6 m. The sweep seeds its first carrier from the model and caps its ladder the same way. "Remove Custom Curves" returns to the model, never to 1:1. `tx_power_calibration_test` covers the model. `anan_backend_test` covers the verbs and the byte on the wire. |
| Receiver protection while keyed (31 dB ADC attenuation) | Implemented (offline, 2026-09-14); live check pending | Both ADC step attenuators park at 31 dB while keyed with the PA enabled: high-priority 1442/1443 (`composeHighPriority`, `mox && paEnabled`) and TX-specific 58/59 (`composeTxSpecific`, `paEnabled`, resent by `AnanClient::setPaEnabled` so it precedes PTT). Matches Thetis "ATT on TX" and pihpsdr `new_protocol.c`. Found on the bench: the radio keyed at 200 W with the receive attenuation still in place. Tests: `anan_protocol_test`, `anan_backend_test` (31 dB on the wire while keyed, receive value restored after unkey). |
| Square-law drive stepping and borrowed curves | Implemented (offline, 2026-09-14) | `predictDriveForWatts` / `fittedDriveExponent` (exponent ≥ 2, ≤ 3) replace the linear watts-per-drive guess in the LP-500 sweep's next-target seed and retry correction; `nearestCalibratedBand` + `kUncalibratedBandDriveScale` (0.4) seed an unmeasured band from the nearest calibrated one, in the sweep and in `RadioModel::calibratedPowerDrive` for RF Power / Tune Pwr; the sweep unkeys at once above 125 % of the abort limit. `tx_power_calibration_test` covers the helpers. |
| Native waterfall rows over the full usable DDC span | Implemented (offline, 2026-09-14) | `AnanBackend::handleSpectrum` emits `waterfallRowReady` with the central 85 % of the DDC's bins on Thetis' display scale and publishes `waterfallFrameCenterMhz/BandwidthMhz` (like the SunSDR's 312.5 kHz native rows), so the widget's stamped history holds everything the DDC saw and a zoom within one DDC rate reveals it instead of starting the outer band from black; only a DDC-rate switch still starts the newly added band fresh. The operator's pan frame rate now survives a rate switch (it reset to 25 fps before). `anan_backend_test`: rows flow and carry 0.85 x rate. |
| Forward/reverse power and SWR from the PA bridge | Implemented (A4, uncalibrated) | Thetis ANAN-7000DLE triplet (bridge 0.12, 5.0 V reference, offset 32; the Orion MkII / 8000DLE row 0.08 / 18 was in use until 2026-09-15 and read 1.5x the LP-500) from the status packet's PA ADCs → `TX:FWDPWR` (watts) and `TX:SWR`, plus raw `TX:FWDADC`/`TX:REVADC`, once per 100 ms while keyed, logged once a second. LP-500 calibration is the next step. |
| CW via the FPGA keyer and sidetone | Planned (A5) | |
| Remote access: aether-anan-bridge (Protocol 2 UDP relay) | Phase 1 live (2026-09-15, LAN): 19.4 Mbit/s relayed, 0 drops, 0 gaps, 60 fps; TUNE and PureSignal 2TONE relayed; phase 2 (session keeper, transmit pacer) built 2026-09-15, WAN impairment test pending | `tools/aether-anan-bridge` (one C++20 file, no dependencies) runs on a machine on the radio's LAN: client packets to its ports 1024..1029 go to the radio, radio replies go back to the client FROM the bridge socket bound to the radio's source port (Aether demuxes by that port), set-IP is rebroadcast on the LAN, one client at a time (most recent sender), discovery relayed so Connect by IP → ANAN at the bridge address works. Every ANAN feature crosses unchanged. Phase 2 (session keeper, DUC pacing from a jitter buffer, resampling of the fixed 192 kHz DUC and PureSignal pair) is next; WireGuard is the only security. Tested from Windows Aether via the bridge on the bridge host (<bridge-host>) to the 7000DLE at <anan-ip>. |
| Host frequency calibration (crystal error, Thetis correction factor) | Implemented 2026-09-15 | `hostFrequencyCalibration` + `frequencyCalibrationNamespace` "anan" + `nominalClockHz` 122.88 MHz: the shared Radio Setup → Frequency Calibration page (zero-beat capture, ppb spin, and for the ANAN a "Thetis factor" entry, 1.00000373 = -3730 ppb) drives `anan.freqcal.set / set_live / get`; the ppb is stored per radio (MAC) in the `Calibration` feature (Hl2FreqCal), and `AnanClient::setFrequencyCorrection` scales every DDC and DUC phase word (`hzToPhaseWord`). `anan_backend_test` checks the DDC2 and DUC phase words at -3730 ppb. |
| Radio network address (Protocol 2 set-IP) | Implemented 2026-09-15 | Radio Setup → Receive → "Radio Network Address": DHCP or a static IPv4, confirmed, then the set-IP frame is broadcast on every interface (`AnanDiscovery::broadcastSetIp`, verb `anan.setRadioIp`); the radio writes EEPROM and resets, the session ends, the operator reconnects from the radio list. `anan_protocol_test` covers the frame. Replaces HPSDRProgrammer for this one job. |
| Diversity receive (DDC0/DDC1 synced pair on ADC0/ADC1, host combiner) | Live (2026-09-15, first bench run OK) | `docs/anan/DIVERSITY.md`. `assignDdcs` diversity branch (DDC0 on ADC0 + DDC1 on ADC1 synced, DDC2 off), `AnanClient::setDiversityActive` tunes both DDCs and ADC1's band-pass with the receiver, `combineDiversity` (pihpsdr rx_add_div_iq_samples) feeds the receive DSP from the pair; verbs `anan.diversity {enabled, gainDb, phaseDeg, reference}` / `diversityQuery`, status id `0x44490001`, persisted as `ext.diversity` (RfGain). PureSignal owns the pair while keyed. UI: Diversity applet (polar picker, sliders, reference) in the side panel, DIV button in RX Controls that enables and opens it; both gated on `hasHostDiversity`. Tests: `anan_protocol_test` (assignment, combiner), `anan_backend_test` (wire, retune, status, restore). |
| Hardware PTT input (mic jack / rear PTT) | Live-confirmed 2026-09-15 (KK68, ANAN-7000DLE MkII: mic PTT keyed and released through the footswitch path) | The status packet's PTT bit (byte 4 bit 0, Thetis network.c:686) is edge-detected in `AnanBackend::observeHardwarePtt` after three agreeing packets and raised as `IRadioBackend::hardwarePttChanged`; `RadioModel` answers with `setTransmit(Footswitch)`, so the key-up runs the MOX path (preflight, calibrated drive hand-over, 31 dB receive protection, PureSignal). Off by default per radio (`ext.hardwarePtt.enabled`, TxSetpoints domain); verbs `anan.hardwarePtt {enabled}` / `hardwarePttQuery`; Radio Setup → Transmit → Hardware PTT. Disabling while pressed releases. Dot/dash bits are decoded but unused: there is no ANAN CW keying path yet. Test: `anan_backend_test` (ignored while disabled, debounce, key/unkey on the wire, release on disable). |
| PureSignal (DDC0/DDC1 synced feedback, WDSP calcc) | Implemented (A6, offline, 2026-09-14); **first live run pending** | `WdspChannel::pureSignal*` wraps calcc (rate 192 kHz, HW peak 0.2899, run/mox/control, `pscc`, `GetPSInfo`); `AnanClient` splits DDC0's synced packets into (reference = DDC1 on ADC index 2, feedback = DDC0 on ADC0) and carries the keyed feedback attenuation on ADC0 (HP 1443, TX-specific 59); `AnanBackend` arms the pair before PTT (`prepareAndFlush`, never for TUNE), feeds the calibrator on the receive thread, steps the feedback attenuation into pihpsdr's 140..165 window once a second (per band), publishes status every 250 ms and persists `ext.pureSignal`. Radio Setup → PureSignal page (ANAN only). Tests: `anan_protocol_test` (composer bytes), `anan_backend_test` (DDC set, frequency override, attenuation, restore on unkey), `wdsp_channel_test` (plumbing). Design and bench procedure: `docs/anan/PURESIGNAL.md`. |
| Radio microphone, speaker audio to radio, wideband, diversity | Planned (A6+) | |

## G2 receive integration trial (2026-09-17)

Separate `anang2` family on `integration/upstream-26.9.3-anan-g2`; does not
replace the `anan` 7000DLE implementation above. Imported upstream G2 RX,
live DDC rates and droop calibration; no TX or multi-receiver claim. Owners,
source provenance, settings isolation, offline tests and deferred hardware
acceptance are in [G2_INTEGRATION.md](G2_INTEGRATION.md). Do not promote this
trial to main until the other changes and existing radio paths are validated.
Per the operator's clarification, unavailable G2 hardware does not block that
merge; G2 retains experimental/RX-only status until separately qualified.

## One settings scope per radio (26.9.3.23)

`ConnectionPanel::prepareAnanEndpoint` sends a unicast Protocol 2 discovery
(60 bytes, [4] = 0x02, port 1024; sdr_receive.v:80-107) to the manual endpoint
and keys the connection by the MAC in the reply, the same identity LAN
discovery uses; the bridge relays port 1024 so this works through it. Without
an answer within 600 ms the old `anan-ip:<addr>` identity is used.
`RadioSettingsMerge::absorb` (RadioModel::handRestoredStateToBackend) folds a
legacy `anan-ip:<addr>` / `anang2-ip:<addr>` scope into the resolved one on the
next connect: copy what only the alias had, document-merge the rest (per-band
maps and named profiles union, alias wins a plain conflict), remove the alias
rows. The set-IP action also gains the real MAC on manual endpoints. No new
wire fact. Regression: `radio_settings_merge_test`.

## Restored state reaches the panels (26.9.3.22)

Connect now publishes the restored diversity and PureSignal status maps
(`publishInitialState`), the Diversity applet re-queries on every connect and
clears on disconnect, and the DIV button follows. Before this the applet's one
query ran before any backend existed and `applyRestoredState` applied the saved
combiner without publishing, so DIV showed off while both ADCs were combined.
The CW client-settings domain is now declared, so keyer speed, pitch, break-in,
delay, sidetone, iambic and paddle settings persist per radio like SunSDR/HL2;
restore goes through `TransmitModel::applyChanges` and never keys. Radio Setup's
Hardware PTT checkbox and PureSignal page re-query on connect. The shared MIC
slider fix (host profile applied before the capability edge) is in the SunSDR
ledger. Loopback regression: restored DIV/PS status published on connect; the
CW domain is asserted in `anan_backend_test`.

## Saved diversity / PureSignal recovery correction (26.9.3.2)

Connection startup now restores the diversity assignment, both DDC frequencies
and ADC1 band-pass atomically with the initial command state. Previously the
pre-connect diversity setup was overwritten by DDC2-only startup; PS unkey
then enabled DDC0/1 at zero Hz. Pair IQ now establishes connection/liveness.
The operator reported RX loss after PS-A + 2TONE, unaffected by ATT changes,
but recovered by restarting or toggling DIV. Loopback regression covers saved
DIV at 384 kHz, pair-only connection, two PS/two-tone cycles and post-unkey
receive audio. Live confirmation of this build remains pending.

## Internal PWR/SWR corrections (26.9.3.3)

The 40 m log showed native ~109 W being corrected to ~72 W above the saved
forward-ADC range. Saved watt anchors predated the 7000DLE detector scaling
change. Prefer the raw ADC anchors; outside their range use native telemetry,
not an obsolete watt correction. Drive/setpoint calibration remains unchanged.
Native meter values retain fractional watts, and calibrated directional SWR
is no longer overwritten by the subsequent native SWR sample. ANAN reflected
power uses its own Thetis detector coefficients (see protocol ledger).
Offline regressions cover each path; comparison with LP-500 on hardware remains
pending. Outside measured calibration ranges, native readings are estimates.

## Voltage-domain meter interpolation (26.9.3.4)

Operator comparison: LP-500 49 W versus app 55 W after the preceding fixes.
The saved 40 m forward curve had no anchors between 9.2 and 73.2 W; linear
watts interpolation at ADC 2010 gave 55.44 W. Interpolating sqrt(watts) versus
ADC, then squaring, gives 49.32 W and preserves every measured anchor.
ANAN now opts into this detector model via `txPowerAdcMeasuresVoltage` for
both forward and reflected calibration. Drive interpolation and persisted
samples are unchanged, and no extrapolation is introduced. Other families
retain their existing detector interpolation. New-build hardware retest pending.

## NNR control placement (26.9.3.5)

Host NNR moved into ADSP with a receiver selector and per-slice level, preserving
backend processing and saved settings. NB remains under VFO DSP. The ADSP
launcher lights when the slice NNR or an existing audio NR stage is enabled.
The GUI, ANAN backend, SunSDR backend, and shared blanker tests passed; live
listening validation remains pending.

## NNR in the VFO DSP tab (v1.0.2)

The VFO DSP tab gains a full-width NNR row (toggle, level slider, value) on its
own grid row between the receive-DSP toggles and the ADSP / ArtemisVoice
launchers. It drives the same per-slice `nr` / `nrLevel` state as ADSP → NNR,
follows changes made elsewhere, shows only when the radio claims
`hasHostNoiseReduction` and the mode is not FM, and enables the level only
while NNR is on. An engaged NNR lights the DSP tab. GUI only: no backend,
persistence or wire change. Owner: `VfoWidget.*`. Test:
`gui_nested_lifetime_test` (`hostNnrRowInVfoDspTab`). Verified live on 2026-12-03 on both the SunSDR2 DX and the ANAN-7000DLE.

## Network diagnostics link stats (v1.0.2)

ANAN read "Off" in the status-bar Network field and Network Diagnostics: the
backend never published `IRadioBackend::LinkStats`. `AnanClient` now counts
frames skipped by DDC sequence gaps (`iqPacketsMissing`; `iqSequenceErrors`
still counts gap events), TX bytes (command packets and the DUC sender), and a
one-second delivery-gap window (`LinkGapWindow`), and emits them once a second
from `anan-rx` with RX bytes and DDC + status + mic packet totals.
`AnanBackend` publishes `linkStatsUpdated` every second from the first DDC frame
until disconnect. RTT stays -1 (not measured). No wire change. Tests:
`anan_client_test` (missing-frame count), `anan_backend_test` (publication,
gap/endpoint/TX bytes, five-frame loss, silent link, not reported after
disconnect). Live check pending.

Diagnostics then described these links with the Flex layout: five VITA-49
category rows read "n/a", and Audio Playback read "Waiting for RX audio" with
~1000 "underruns"/s that were the 1 ms fallback drain finding the
already-drained intermediate buffer empty (by design on the arrival-driven
PortAudio path). `LinkStats` now carries an optional per-stream breakdown
(`LinkStream`: name, bytes, packets, lost or -1 when unsequenced), and the
dialog relabels those rows with it. For any non-Flex backend the audio panel
reads `AudioEngine::rxPlayoutStats()` instead: frames fed per second (24 kHz
nominal), time since the last block, PortAudio output-ring fill and target,
and ring starvations (partial + empty), with captions renamed to match (IQ
arrival gap, ring starvations). Qt audio output shows "not measured on this
output". Flex is unchanged.
ANAN rows: each DDC that has carried IQ (`DDCn IQ`), Status, and Mic once it
flows; status and mic loss now count skipped frames too. `anan_backend_test`
checks the DDC and status rows. Live check pending.

Transmit: `LinkStats::TxPath` is counted lock-free in the TX pacer thread
(`TxPathCounters`) and published with the link tick (`TxPathPublisher`):
keyed state, datagrams sent and per second against nominal, datagrams sent as
silence because the TX audio queue was empty, late restarts (the pacer fell
more than one packet behind and `advance*Deadline` resynchronised), worst send
lateness in the last second, and send failures. Shown in a new Transmit panel
in Network Diagnostics (non-Flex only). No wire change.
ANAN nominal is 800 DUC datagrams/s. RTT stays not measured: Protocol 2 has
no replies. Tests: `anan_backend_test` keys MOX on loopback with no TX audio
and checks ~800/s, lateness, and silence-padded packets. Live check pending.

Live, ANAN-7000DLE (FW 2.2.3), 2026-12-03: Network Excellent with no throttle
across MOX (the DDC stream keeps flowing while keyed). RX speaker 24.0 kHz, 0
ring starvations, 0 IQ lost, 1 ms worst IQ gap. TX audio 24.1 kHz while keyed,
6-7 silence-padded DUC packets per session (at key-down), worst send lateness
1.2-1.5 ms against the 1.25 ms DUC period. The pacer restarts its schedule only
past two periods (2.5 ms, `advanceDucDeadline`); below that a late packet is
followed immediately by the next, a two-packet burst the radio's DUC buffer
absorbs. Late Restarts in the Transmit panel is the count to watch on long MOX.

Round trip by ICMP echo (v1.0.2): `IcmpPinger` sends one 32-byte echo
per second to the radio's address from a worker thread (Windows
`IcmpSendEcho`, no privileges needed) and times the reply with the steady
clock, so a LAN radio reads e.g. 0.31 ms instead of "< 1 ms". The echo is
answered by the radio's network stack, outside its SDR protocol; nothing in
that protocol changes. `LinkStats` carries `rttUs`/`rttMaxUs` beside `rttMs`;
a reply older than 3.5 s publishes -1. Other platforms, or a radio or path
that blocks ICMP, keep "not measured", and the support log says once that five
echoes went unanswered. Pre-check 2026-12-03: both bench radios answer ping in
under 1 ms. Tests: `sunsdr_backend_test` and `anan_backend_test` time loopback
echoes on Windows. Live check pending. While keyed the RX speaker path is still fed at 24 kHz (silence, or MON)
with an empty output ring; Audio Health labels it "TX: silenced / MON".

## Consistent RX spectrum units (26.9.3.6)

RX spectrum and waterfall now use shared `HostSpectrumCalibration` to convert
`Hl2Spectrum` into antenna-referenced dBm/Hz, including symmetric Hann ENBW
(1.5*Fs/(N-1)) and the analyzer's factor-of-two magnitude convention. ANAN retains
its Thetis 5.259 dB display reference; SunSDR uses its existing 18.98 dB receiver
reference plus operator trim, adds attenuation and subtracts preamp gain.
SunSDR's S-meter also gains the missing front-end correction. Both SunSDR physical
receive streams and their native waterfalls are covered. No wire encoding or
IQ demodulation changes; audio-volume defaults and saved thresholds are preserved.

The UI shows units and RBW. Display → RX comparison scale selects -150 to -60
and disables FFT Floor Auto through the existing per-band display path. Apply on
each radio/band being compared; saved display preferences are not overwritten
at startup. AUTO AGC subtracts the presentation shift, while AGC/H guides add it,
preventing the display fix from silently changing receive gain. Metadata uses
existing capability extensions; the SunSDR display worker reads an atomic offset.

Verification includes synthetic tone-power integration, white-noise density
across rates/FFT lengths, front-end compensation and backend calibration restore.
See `docs/sunsdr/RX_DISPLAY_CALIBRATION.md` for method and limitations. Absolute
antenna-port calibration and RX-only hardware smoke remain operator checks.
Upstream conflict risk: shared spectrum UI and AUTO AGC wiring. No new wire fact
or settings schema; existing trims and per-band settings remain authoritative.
