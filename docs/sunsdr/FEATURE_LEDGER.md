# SunSDR2 DX feature ledger

Last updated: 2026-12-11. Upstream base:
`586223dee0be201f8a4a2318562fe08e14e52b40`. SunSDR head at creation:
`b6187384`.

**Done** means implemented and covered by tests or documented live RX use.
**Partial** means useful with a known gap. **Planned** means not product-enabled.

## DMR, System Fusion and D-STAR receive; voice codec plugins (2026-12-11)

**Partial.** The digital-modes dialog gains D-STAR, DMR and Fusion tabs that
decode on the host from slice A's IQ. No external modem is needed. The three
share the slice IQ tap, so starting one stops the others.

DMR (`src/core/dmr/`) is Tier II receive. The chain is 4FSK discriminator,
RRC filter, then sync fit, with automatic polarity, frequency offset and
slot (from CACH). It decodes slot type (Golay), EMB (QR 16,7), BPTC(196,96),
full LC (RS 12,9) and embedded LC. The tab shows the talker and talkgroup per
time slot, the colour code, a call log with lengths, and grey rows for
beacon/idle periods with no call. Callsigns come from a RadioID `user.csv`
or `DMRIds.dat`. Live: N3QEM 145.16375 locks at CC 13, and its 64 s idle
beacons are logged. Live on 152.285 MHz (2026-12-11): a call decoded with
its IDs (TS1, TG 1, from 1632) and played through a codec plugin; weak
calls from the same repeater (each AMBE frame needing ~2.3 corrected bits)
play rough and their checksum-protected IDs usually fail.

Noise protection: a call opens only on a clean voice sync (fit quality
0.18) followed by two voice bursts whose EMB decodes with at most one bit
error and the same colour code; their frames are held and handed over
when the call opens. The shown colour code changes only after three equal
reads, and slot types count only with at most one Golay error. When the
tracked timing goes quiet for three bursts the receiver searches again and
moves to another station's timing. On 22 live captures this opened a call
only on the one with real voice (the previous receiver opened 360 ms
"calls" on fading idle traffic). A call with the privacy service option
or a PI header is flagged encrypted and its voice never reaches the codec.
`dmr_iq_receiver_test <capture files>` replays captures.

Fusion (`src/core/ysf/`) shares DMR's 4800-baud front end
(`src/core/fsk4/`). It locks on the 40-bit frame sync once a FICH decodes
(Golay(24,12), K=5 Viterbi, CRC), in either polarity. It shows source,
destination, uplink/downlink repeaters, DG-ID and mode, from header and
terminator frames or, joining late, from the DN data channel. DN (V/D
mode 2) voice is reduced to the 49 AMBE+2 parameter bits for the plugin.
VW (IMBE) and V/D mode 1 voice are not decoded yet. Verified on synthetic
signals only; no live Fusion signal heard yet.

D-STAR receive is phase 1: header and 20-character message. It has no late
entry yet and no voice.

**IQ tap fix.** SunSDR wire IQ is the conjugate of analytic IQ: a signal
above the NCO arrives at a negative frequency. `setSliceIqTap` now delivers
analytic IQ. Before the fix, DMR locked but did not decode, and off-centre
D-STAR offsets were mirrored.

**Voice.** The app ships no AMBE codec. A user-installed plugin (C ABI in
`sdk/dvcodec/dvcodec_abi.h`, MIT; see `docs/dv-codec-plugins.md`) is loaded
on DMR Start. During a call, its speech replaces slice A's audio through
`IRadioBackend::setSliceAudioSubstitute` (SunSDR: slice 0, 24 kHz stereo).
While DMR or Fusion receive runs, slice A never plays its own FM audio:
decoded speech during a call, silence otherwise (tying the mute to lock
let the raw audio through whenever a weak signal dropped lock). Speech is
raised by a fixed x24 to the level of the slice's FM audio, so AF sets
both alike. Each call logs a codec check: frames, unusable frames,
corrected bits per frame (random input averages 2.95), level.
Mode 1 takes DMR air frames; mode 3 takes 49-bit AMBE+2 parameters for
Fusion DN. Plugins are git-ignored and excluded from the installer and MSIX.
Tests: `dmr_iq_receiver_test`, `ysf_iq_receiver_test`,
`dstar_iq_receiver_test`, and `dvcodec_loader_test` with the tone-only
test plugin.

**Signal ID tab.** It listens on slice A (same IQ tap, so it takes turns
with the receivers above) and names each transmission when it ends, with
the evidence. It tracks a noise floor (20th percentile over 10 s); a
signal starts at 8 dB over the floor for 60 ms and ends after 300 ms under
4 dB. Analysis (`src/core/sigid/`, off the IQ thread) measures occupied
bandwidth, FM deviation, FSK levels, symbol-rate lines (1200/2400/4800/9600),
audio tones and CTCSS. DMR and Fusion are confirmed by their own receivers.
1200-baud AX.25 is decoded (FCS-checked) and shown as `SRC>DEST,PATH: info`
(APRS when UI/PID F0). Other 4800-baud modes are inferred: 4 levels means
P25-like, 2 levels means D-STAR-like GMSK. P25 phase 1 is identified by
its frame sync (two or more NIDs with the same NAC) and shows the NAC and
the data units seen (voice, trunking control, data); the NID's BCH code is
not decoded, so a NAC can be misread on a weak signal. Live on 149.2 MHz:
P25 data, ~120 ms bursts every ~4 s. A button opens the matching tab.
Live on 144.390: APRS packets via KV3B-1 decoded with callsigns; undecoded
and weak bursts are labelled as such, not guessed. Test:
`sigid_classifier_test` (synthetic carrier, FM voice with CTCSS, tone, APRS,
4FSK, GMSK, 9600; or a capture file).

## GEN-band frequencies restored at start-up (2026-12-11)

**Done.** `applyRestoredState` rejected any saved frequency above 148 MHz,
so a slice left out of band (GEN) came back on a band default. Main, sub
and RX2 slices now restore anything from 100 kHz to 184.32 MHz (the top of
the 122.88 MHz ADC's third Nyquist zone), and `tuningMaxHz` matches. Live:
151.393 MHz restored. Test: `sunsdr_backend_test` (149.2 MHz case).

## Repeater list in RX Controls; RepeaterBook import, CHIRP export (2026-12-11)

Ported from ArtemisSDR. The memory list imports a RepeaterBook CSV export
(auto-detected by its `Output Freq,Input Freq` header). The output frequency
becomes RX, |input - output| the offset, `+`/`-` the shift, and the uplink
tone the CTCSS. Digital-only rows, DCS rows and repeaters already in memory
(same frequency and tone) are skipped and listed. The operator picks the
group, which defaults to the state most rows are in. Export offers CHIRP CSV
alongside SmartSDR. When a SunSDR slice is in FM, RX Controls shows a
scrollable repeater list below ATT. The list searches by frequency, call,
town and group. It shows the current band by default, with an All toggle. It
highlights and scrolls to the repeater you're tuned to. One click recalls
the memory. Recall tunes first, then applies the shift and tone. The SunSDR
sets `m_frequencyHz` synchronously in `tune()`, so they are filed under the
new frequency's `fmRepeater` key. Tools > Repeaters... opens the memory list.

## 2 m FM repeater offset, CTCSS and APRS TX (2026-12-11)

**Repeater offset and CTCSS.** The FM applet's offset direction, offset and
tone controls now reach the SunSDR (`setSliceRepeaterOffsetDir`,
`setSliceFmRepeaterOffset`, `setSliceFmToneMode`, `setSliceFmToneValue`).
The TX carrier is `txReceiveFrequencyHz() + repeaterTxShiftHz()` in FM/NFM
only, and the post-TX carrier restore returns to the receive frequency
(`TxSessionPlan::vhfCarrierRestoreHz`). Choosing a direction with offset 0
fills the standard split (10 m 100 kHz, 6 m 1 MHz, 2 m 600 kHz, 1.25 m
1.6 MHz, 70 cm 5 MHz). The tone runs through WDSP TXA's CTCSS generator
(`WdspChannel::setTxCtcss`, `SetTXACTCSSFreq` now declared in
`aether_wdsp.h`). Offset, direction and tone are remembered per receive
frequency (kHz key, 500 entries) in the `fmRepeater` operating-state
extension, which `RadioStateMemory` now admits in the Tuning domain (the
store had silently dropped it). While keyed in FM the VFO shows the TX
frequency. Live 2026-12-10: 147.300 +600 kHz / 146.2 Hz opened the repeater.

**No GUI-thread joins on TX/idle threads.** `SunSdrStream::stopIdleTraffic`
pauses the idle pacer under a mutex instead of joining it (the thread is
joined only in `close()`), and `SunSdrBackend` retires the TX pacer thread
(`retireTxPacerThread`) instead of joining it on the GUI thread. A join while
a VST DLL was loading deadlocked on the Windows loader lock and froze the app
(seen 2026-12-10 with cdb stacks).

**APRS / AX.25 TX truncation.** The host TX chain (WDSP TXA plus resamplers)
holds 200-300 ms of audio, and the modem stopped feeding at the last flag, so
the closing flags and FCS never left the radio and no APRS packet was ever
decoded. `Ax25HfPacketDecodeDialog::beginTransmission` now appends 1000 ms of
silence (`kTxDspFlushMs`) to every AX.25 transmission. `ax25_sunsdr_fm_loopback_test`
(build-only, not registered) sweeps the flush: 0-200 ms fails, 300 ms and up
decodes. Live 2026-12-10: beacons and WXBOT/SMSGTE messages reached APRS-IS
via W4TTU-10, and WXBOT replies were received.

Tests: `sunsdr_backend_test`, `sunsdr_tx_dsp_test`, `radio_state_memory_test`,
`aprs_messenger_test`, `aprs_packet_test`.

## VST wet mix aligns the dry to plug-in latency (2026-11-16)

`VstChain::processBlock` mixes the wet chain output against a copy of the
chain's dry input delayed by the summed reported latency of the stages that
processed the block, instead of the undelayed copy. Below 100% Wet the raw
signal had been reaching the operator as a pre-echo of its own processed
version — a VST3/VST2 plug-in reporting latency L emits source T at position
T+L, and the unprocessed copy arrived L early (ANAN operator report, Wet 85%:
"I can HEAR BOTH" — bench 2026-11-16). The ring is one per hosting context
(`m_drySync`: audio thread; `m_dryAsync`: async worker), counts processed
frames so the async stage's drop-oldest cuts never misalign the blend, and
restarts after a >0.5 s gap (TX bypass, master-off) rather than mixing in
stale audio. 0% stays transparent, 100% stays pure wet: bit-for-bit
unchanged. The Wet knob now carries a tooltip explaining the blend
(`StripVstPanel`, `ClientVstApplet`). Shared engine fix: SunSDR and ANAN RX
flows both benefit; no wire fact, persistence format or settings document
changed. Regression: `vst_chain_test` (FakeRuntime now honors its reported
latency, aligned-blend and stale-gap checks, async pipeline offsets).
Design: `docs/architecture/vst-plugin-hosting.md`.

## Artemis bridge TX telemetry (2026-10-15)

The deployed bridge suppressed all radio stream datagrams during TX, including
power and hardware-PTT telemetry. The pinned-source bridge build now forwards
the existing 22/34/42-byte telemetry envelopes while retaining RX IQ suppression
and the original TX pacer. Ownership: `src/core/backends/sunsdr/bridge/`,
`tools/rebuild-sunsdr-bridge.ps1`; source provenance, offline tests, deployment
and rollback are recorded in the maintainer's private notes.
No application behavior, persistence, TX command or new wire fact changes.
Upstream conflict surface is the external Artemis bridge's receive filter.
The old binary fails the kernel-isolated relay regression; the replacement
passes it and all 4,122 policy checks. Deployed on `<bridge-host>` with the running
checksum and both UDP listeners verified; the original is retained for rollback.
Physical RF output and live meter confirmation remain operator checks.

## TX VST restart state and host stalls (2026-10-14)

Shared `AudioEngine` master BYPASS no longer persists the temporary TX VST
disable; unrelated rack saves preserve the pre-bypass enable choice too.
The existing `VstChainTx` document and per-entry choices remain authoritative.
Windows VST2/VST3 startup commands no longer time out behind a slow plugin on
the shared plugin UI thread (or free an instance still being initialized).
The x86 helper control wait services synchronous owner-window messages to
avoid editor-open deadlocks. State saves/restores no longer block audio:
contended blocks pass dry without faulting the entry, then wet processing
resumes; state-file disk I/O runs outside the processing lock.

Owners/upstream conflict surfaces: `AudioEngine`, `aether-vst-bridge`, tests.
Offline regression: `client_dsp_persistence_test` and
`vst_bridge_threading_test` (real bridge, synthetic DLL, 31 s startup stall,
500 ms save stall, editor owner-message exchange). All five focused targets
passed: those two plus `vst_chain_test`, `vst_rack_widget_test` and
`tx_voice_processor_test`. The persistence regression fails against the
original `AudioEngine` and passes with the fix. Strict test-registration and
engine-boundary checks passed. The full canonical Windows build/deployment
passed, with the changed translation units compiled. No new wire fact, backend
change, active-TX restore or physical radio keying. Steve's exact plugin set
and steady-TX hiccups still require reporter confirmation: arbitrary plugin
processing/editor hangs and audible dry/wet changes are not eliminated by
these host fixes. Details: `docs/architecture/vst-plugin-hosting.md`.

## TNFs remembered with the radio (2026-11-04)

Tracking notch filters were session state on this backend, inherited from the
Hermes-Lite 2 path it copies: `openSession` cleared the record list on every
connect, RadioModel drops its TnfModel on disconnect, and the HL2 comment says
there is nowhere in an HL2 for a permanent notch to persist. This fork has the
per-radio store, so a notch now lives there like the squelch and AF bands.

The set is saved under `rxDsp.notches` (`[{centerHz, widthHz, active}]`), gated
by the RxDsp domain `RadioStateMemory` already copies opaquely, and the backend
emits `operatingStateChanged` after every create, move and remove so the store
follows. `applyRestoredState` replaces the set from the store (bounded by
`maxNotchFilters`, widths clamped to `Hl2RxDsp::kMinNotchWidthHz`..6000 Hz, a
record with no usable centre dropped) and seeds all four DSP mirrors before the
connect; `openSession` reseeds them, and `publishInitialState` reports each
record through `notchChanged` so the panadapter markers come back. Ids are
minted fresh on restore and never recycle. "Make Permanent" stays hidden on
this radio: every notch is kept, and the Flex-only flag would say less than that.

The same change landed on the ANAN backend the same day. Regression target:
`sunsdr_backend_test` (TNF restore round trip), `anan_backend_test`
(`tnf persist:` group, including the reconnect replay). On-air check pending.

## TNF width display and edge resizing (2026-10-14)

`SpectrumWidget` previously rounded the notch to integer pixels and imposed a
four-pixel minimum. At a 312.5 kHz span on a 1000-pixel canvas, both 100 Hz
(0.32 pixels) and 500 Hz (1.6 pixels) therefore drew the same four-pixel band.
The overlay now paints fractional-pixel RF edges with antialiasing, independently
of its generous mouse hit area. Hover text refreshes on model changes; overlapping
notches keep the hovered ID when opening their menu or starting a drag.

Either vertical edge can be dragged horizontally with the opposite RF edge
fixed; the centre handle moves the notch and the existing vertical body gesture
still adjusts width. Width presets now include 1000 and 1500 Hz, subject to
backend limits. SunSDR retains its 200–6000 Hz host-WDSP range. Edge edits send
one centre/width delta, avoiding two DSP mask rebuilds per motion. `TnfModel`
applies its optimistic state before dispatch so a synchronous backend's clamped
reply remains authoritative instead of being overwritten after signal return.

Owners/conflict surfaces: `SpectrumWidget`, `TnfModel`, `MainWindow_Wiring`.
Regression target: `tnf_interaction_test` (real widget/menu/rendering plus model,
no radio or discovery construction), 15 cases passed. `wdsp_channel_test` passed;
the loopback `sunsdr_backend_test` passed on rerun after one non-reproducing VHF
antenna assertion failure. Strict test-registration and engine-boundary checks
and the edited UI's accessibility audit passed. The full canonical Windows
application build and deployment passed, including recompilation of the changed
translation units. Deployed-app startup connected to SunSDR2 DX; live spectrum
and waterfall, a 1500 Hz TNF readout and its horizontal resize cursor were
observed. The full RX-only hardware checklist (including audible continuity and
all modes/bands) remains an operator check; UI control was left with the active
operator. TNFs remain transient; no persistence, wire protocol or TX change.

## QSO trial checkbox visibility (2026-09-23)

The confirmation and Auto reply controls now use the shared theme-aware checkbox
indicator style: a visible unchecked outline and an accent-filled checkmark when
checked. This fixes native indicators disappearing under the dark application
stylesheet. Verified with `checkbox_style_test` and `send_assist_ui_test`.

## Single-RX SSB QSO trial (2026-09-23)

- `QsoTrialDialog` combines completed Copy Assist transcripts with editable
  Send Assist drafts. Operator approval is consumed once before transmission.
- Optional, nonpersistent Auto reply arms one callsign-repeat request per
  manually started listening cycle, gated by fresh quiet ASR activity. Reports
  remain operator-approved; readability is manual and strength uses the real
  single-RX meter with the default HF scale.
- `QsoAssistDraft` recognizes conservative compact/phonetic callsign candidates.
  `AsrEngine` adds a worker reset barrier to suppress stale pre-reset results.
- Uses existing Send Assist/TransmitModel routing, no new protocol or direct PTT.
  Source ownership, limits and operator checks: `docs/qso-assist-trial.md`.
- Offline coverage: `send_assist_ui_test`, `asr_engine_test`. Live RF untested.
  Conflict surfaces: MainWindow, Copy Assist, ASR engine, Send Assist.

## Send Assist ham pronunciation (2026-09-23)

`HamSpeechText` now uses explicit English letter-name spellings for common
Q-signals/initialisms, including the operator-requested `QRZ → cue ar zet`.
Callsign Z retains Zulu. ARRL common Q-signals, WSJT mode names, plural QSO/QSL,
report-plus-strength and attached frequency/power/band units have regression
coverage. Lowercase ordinary words are protected from ambiguous initialisms.
The settings dialog adds validated whole-token pronunciation overrides under
`SendAssist/Pronunciations`, shared by typed Preview, Speak and macros.
Invalid edits leave existing rules intact; blank rules restore built-ins.
Sources, choices and voice-dependent limits: `docs/tts-pronunciation.md`.
No model/inference change or added inference latency, and no radio wire change.
Tests: `ham_speech_text_test`, `send_assist_ui_test`; no physical radio keying.

## Send Assist latency correction (2026-09-23)

Ryan's stock full-clip inference caused multi-second first-audio delays.
The existing Qwen weights now run through pinned external `faster-qwen3-tts`
0.3.2 CUDA graphs, with preset startup warmup, bounded in-memory phrase reuse,
and incremental NDJSON PCM through TtsClient to local Preview and the existing
TX speech queue. WAV-only endpoints remain compatible. Streaming resampling
retains filter history; transport chunks have no artificial fade between them.
Stop cancels the stream, and malformed/truncated/error streams terminate the
over through the existing PTT owner. No new radio wire commands or capabilities.

RTX 4090 evidence: 265–268 ms first audio from warm accelerated Ryan directly;
433–576 ms first HTTP audio, about 2 seconds synthesis for 6 seconds audio; cached
repeats 1–2 ms. Hardware speaker/RF latency remains unmeasured. See
`docs/tts-send-assist.md` for cold-start/model-switch limits and dependency
provenance. Regression coverage includes fragmented/malformed stream parsing,
early HTTP delivery, cancellation, cache invalidation/eviction, continuous
resampling, and seamless TX PCM chunk boundaries. Live dummy-load validation
remains pending; no physical radio was keyed.

## Send Assist (26.9.3.17)

Shared host TX text-to-speech feature: `ClientTxSpeechSource` replaces the mic
before `TxVoiceProcessor`'s strip/limiter and existing MON/backend submission.
`SendAssistController`, `SendAssistPanel`, `SendAssistSettingsDialog`, and
`src/tts/` own the status-bar **TTS** dock, local preview, text preparation,
eight macros, voice library, HTTP client and 48 kHz conversion. All keying uses
`TransmitModel::PttSource::VoiceKeyer`; Speak/macros carry `markTxKeying`.
Stop cancels pending rendering/keying; external unkey, disconnect, capture loss,
panel teardown and the five-minute bound end playback. Idle speech suppresses
the mic; queue pressure retains sentences and Stop/restart generations prevent
stale clips from entering the next over. Active TX is never restored.

`tools/canary/tts_server.py` and its isolated workers provide Qwen3-TTS 1.7B
preset/design/clone speech and Chatterbox Turbo reference speech. RTX 4090 WSL
smoke passed for all four paths (finite, non-silent 24 kHz WAVs), health and the
15-voice starter library. Earlier disk-full damage to zero-byte VoiceDesign
cache files was repaired without deleting the cache. Native Windows Python is
an unverified manual alternative. Cloned-voice style/speed instructions and
automatic preset-to-Chatterbox fallback are not implemented; see
[`../tts-send-assist.md`](../tts-send-assist.md).

Settings root: `SendAssist`; standard PersistentDialog geometry separately.
Tests: `ham_speech_text_test`, `send_assist_gate_test`, `tts_client_test`,
`client_tx_speech_source_test`, `tx_voice_processor_test`, `send_assist_ui_test`,
and `tests/tts_server_test.py`. **Live on-air/dummy-load check pending**: no radio
was keyed for this work. No SunSDR wire fact, backend capability or per-band
state changed. Upstream conflict surface: AudioEngine, TxVoiceProcessor,
MainWindow*, PanadapterApplet, TransmitModel's PTT-source enum, CMakeLists.txt,
tests.cmake and the canonical build/deployment script. The latter now normalizes
WSL's executable-search environment before VS discovery and recognizes VS 18.

## Send Assist service supervision (26.9.3.18)

`SendAssistPanel::setServiceState()` (light + label + Start TTS button in the
voice row, object names `SendAssistServiceLed` / `SendAssistServiceState` /
`SendAssistServiceStart`, signal `startServiceRequested`). `TtsClient` adds
`TtsHealth`, `parseHealth()` and the `healthChecked` signal; the controller
derives Down / Starting / Loading / Ready / Failed from engine states, polls
`/health` at 30 s / 15 s / 3 s, and `ensureServiceForRequest()` launches the
local service when Speak or Preview find it down. Tests: `send_assist_ui_test`,
`tts_client_test`. No auto-start at app launch by operator choice.

## VST shell module expansion (26.9.3.18)

`VstPluginScanner::scan()` takes a `ModuleDescriber` (production:
`bridgeModuleDescriber()` over the bridge's newly exported `acvst_describe()`)
and lists one row per audio-effect class of every VST3 module, so Waves'
WaveShell files expand into the plug-ins they carry ("NS1 Stereo (Waves)").
`PluginInfo::classUid`/`vendor`, `VstChain::Entry::classUid`, persisted as
`classUid`/`name` in `VstChainRx`/`VstChainTx`; `createBridgeRuntime()` loads
through the new `acvst_load_clear_vst3_class()`; state files hash
`<path>#<uid>`. Describe cache `<AppLocalData>/vst-scan-cache.json`. Smoke CLI
`--describe` / `--class-uid`. Bench 2026-09-24: 12/18/8/0 classes in the four
shells, NS1 Stereo loads stereo by class, bogus class refused. VST2 shells not
enumerated. Rack check confirmed by the operator the same day (38 Waves rows).
Follow-up: sidechain-equipped plug-ins (EMO-D5) failed "Activate failed"
because the bridge only named one input bus; `wire_buses_and_activate` now
covers every bus (aux inputs silent, aux outputs discarded) and logs the bus
inventory. Smoke: EMO-D5 Mono/Stereo, CLA-2A Mono, NS1 Stereo, Clear all load.

## Hosted VST plug-in chains (26.9.3.10)

Shared client-audio feature, Windows only (`ENABLE_VST`/`HAVE_VST`): `src/core/vst`
(`VstChain`, `VstAsyncStage`, `BridgeRuntime`, `VstPluginScanner`) over the vendored
ArtemisSDR-Next bridge in `third_party/aether-vst-bridge` (VST3 via the MIT
Steinberg SDK submodule, clean-room VST2, 32-bit VST2 through
`artemis-vst2-x86-host.exe`). RX insert in `AudioEngine`'s 48 kHz slot after the
resampler; TX as `TxVoiceProcessor::Stage::Vst` in the reorderable strip. GUI:
`StripVstPanel` (ArtemisRack) in the Artemis strip, `ClientVstApplet` tiles,
`VstRackWidget`, `VstBrowserPane`, Radio Setup → Plug-in folders. Settings
`VstChainRx`/`VstChainTx`/`VstScanFolders` (app-wide); state under
`vst-state/<scope>/`. Tests: `vst_chain_test`, `vst_rack_widget_test`; smoke CLI
`aether-vst-smoke` loaded 62 of the operator's plug-ins. Live audio check pending.
Design: `docs/architecture/vst-plugin-hosting.md`.

## Host TX profiles (26.9.3.9)

`TransmitModel::HostTxProfile`: named bundles of TX filter cut, mic gain, speech
processor and monitor for every backend that reports `canTransmit`,
`hasTxFilterControls` and no `hasProfiles` (SunSDR, ANAN, HL2). The TX applet's
existing profile dropdown lists them, with SAVE and a Save As / Rename / Delete
menu. The active profile is the source of truth on every band: a backend's
per-band recall is re-asserted once from the model's working copy and a value
the backend still steps itself is adopted, never fought; nothing is re-asserted
while keyed. Drive, tune power and antenna stay per band in the backend. Stored
per radio under the `txProfiles` feature document (`RadioSettingsScope`), seeded
with Rag Chew / DX / Digital on first use. Flex keeps its on-radio profiles.
Test: `transmit_model_test`. Live check pending.

## Shared multi-receiver integration (26.9.3.8)

ANAN gains two windows/eight slices; SunSDR's four-slice capacity is unchanged.
Shared `RadioModel::addSliceOnPan` now translates neutral pan IDs through the
existing backend mapping, and `addSlice` uses that seam for non-Flex radios.
`Hl2RxDsp::Config::spectrumEnabled` defaults true, preserving SunSDR analyzers;
ANAN disables redundant FFTs for its subsidiary slices. RadioStateMemory adds
an ANAN `multiRx` extension gate without changing the SunSDR documents. Conflict
surface: RadioModel, RadioStateMemory, Hl2RxDsp, and engine source registration.
Focused SunSDR/HL2 regression tests are required; live RX smoke remains pending.

## Floor-relative panadapter colours (26.9.3.7, private integration branch)

Implemented offline: **Display → Heat Floor ± dB Colors…** edits signed dB
stops with Auto/Manual/Absolute anchors, live reference capture, a cross-radio
favourite, and per-band/radio persistence and display cloning. Existing palettes
migrate as Absolute. Both CPU and GPU use the same effective stops. RX samples,
audio, gain and wire protocols are unchanged. Shared display/settings code is the
upstream conflict surface. Focused math, editor and band-state tests pass; live
RX visual comparison remains pending. See the [implementation and RX checklist](../architecture/panadapter-heat-map-floor-anchor.md).

## Branch-only upstream trial (2026-09-17)

Build **26.9.3.1** on `integration/upstream-26.9.3-anan-g2` selectively integrates menu/dialog lifetime
fixes, FFTW setup synchronization, corrected FFT trace width, NR2 transient
reset, waterfall UTC markers and global VFO appearance defaults. Guide styling
also covers the new waterfall timestamp lines. Existing Display/fold preferences
and band-state ownership remain intact. New configuration: per-pan marker
intervals in `Display`, and the nested `VfoDisplayDefaults` document. No SunSDR
wire facts or TX routes change. Shared display/audio/settings files are the
upstream conflict surface. Source commits, tests, pending hardware checks and
the operator's branch-only promotion rule are recorded in
[UPSTREAM_26_9_3_TRIAL.md](UPSTREAM_26_9_3_TRIAL.md).

## Connection and wire protocol

| Feature | Status | Owner / notes |
|---|---|---|
| LAN discovery and direct IP | Done | `SunSdrDiscovery.*`; live radio `<sunsdr-ip>:50001`. |
| Routed/VPN Artemis bridge | Done / live remote recheck required | Connect by IP offers `SunSDR2 DX / Artemis Bridge`, resolves IPv4 host names, and—matching Artemis's `UseBridgeEndpoint` path—accepts the manually trusted endpoint without gating it on discovery. The existing control/stream handshake verifies the bridge on ports 50001/50002. The routed family/profile is persisted, and `connect ip <host> sunsdr2dx` exposes the path to automation. Protocol/topology evidence is the authorized `tools/Artemis.SunSDR.Bridge`; no packet capture was used. No operating-state persistence change. Upstream conflict risk is localized to the shared Connect by IP family selector and automation documentation. |
| Per-band panadapter min/max | Done / live radio recheck required | Client-memory band snapshots capture the effective `SpectrumWidget` vertical range rather than the potentially stale wire/model range. Recall synchronizes the widget, `PanadapterModel`, decoder range, and SunSDR backend persistence, so each band retains its independently adjusted minimum and maximum across band changes and restarts. Both dedicated Band buttons and the shared cross-band tune path (orange band-stack memories, typed frequency, and pan click) capture the departing band and recall the destination. `AbsoluteJump` bookmark recalls now enter that path, and non-Flex HF-to-HF jumps perform the transition before the legacy `<=54 MHz` Flex preselection shortcut. Persistence remains in the existing radio-scoped band feature document. No protocol change or packet capture. Upstream conflict risk is localized to shared non-Flex band capture/recall wiring. |
| Command codec/transport | Done for RX | `SunSdrProtocol.*`, `SunSdrTransport.*`; byte and transport tests. |
| Bootstrap/start/stop | Done | One-shot Start; first valid IQ proves connection; ordered Stop/close. |
| Keepalive | Done | Prevents the former roughly 20-second stream loss. |
| Live-session heartbeat | Done / live verified 2026-12-07 | Sends the u32-zero `0x18` keepalive every 2 s after validated connect. `0x5A` (state repeat) is sent only when 0x1F telemetry has been silent for 3 s (`ARTEMIS_SUNSDR_STATE_REPEAT=1` restores the old every-2-s bundle for A/B). The old ArtemisSDR `0x5A` + `0x18` bundle claimed to mimic ExpertSDR, but the 2026-03-11 captures show ExpertSDR sends nothing on 50001 for 20 s of idle while the radio streams 1562.52 IQ datagrams/s to it, gap-free, telemetry 47.6/s. With the 2 s `0x5A` the radio sent this app 1557-1560/s (-0.23%) with contiguous sequence numbers in every logged 60 s window: the "under-nominal wire rate" of the PC audio row was this command, not the radio. Live 2026-12-07 on SunSDR2 DX: 1562.52/s in every clean 60 s window, telemetry 47.6/s, power/PTT telemetry through TUNE, no fallback 0x5A sent; RADE decoding restored. |
| Rear hardware PTT | Done / live certification required | `0x1F/01` rear-jack bit 0 is edge-routed through the serialized TX controller; MIC2 bit 3 shares the same safe path. Active PTT is never persisted/restored. |
| External PA preference | Done / live certification required | Per-band persisted `xPA` TX control with an explicit warning-style checked state and `xPA ON` label. Artemis ordering is preserved: no unconditional `0x24=0` entry write; enable only after MOX, disable before MOX release. Changes while keyed are refused. |
| TX spectral-cleanliness chain | Done offline / live two-tone certification required | Artemis-equivalent WDSP TX CFIR (operator `CFIR ON/OFF`, default ON, per-band persistence, idle-only changes), ALC 10 ms/+3 dB, leveler 100 ms/+15 dB, 64-sample block-linear input peak guard (0.85 target, 350 ms release), linear 257-tap 192 kHz→39.0625 kHz anti-alias conversion, and current native-Artemis 5.12 ms deadline resynchronization that prevents late catch-up packet bursts. The anti-alias stage is mandatory. Artemis's native SunSDR path has no adaptive PA-feedback PureSignal loop, so Aether does not claim cancellation of PA-generated IMD. |
| Live TX panafall | Done offline / live visual recheck required | During MOX/TUNE, Aether analyzes the exact post-DSP, post-resampler 39.0625 ksample/s IQ sent to the radio and maps it into the existing RF viewport at its true occupied bandwidth, matching Artemis's `TxSpectrumSource` behavior. The analyzer applies the load-bearing Q-first wire transformation (`Q+jI`) so DIGU renders above and DIGL below the carrier, and uses Artemis's fixed -75 dB display offset/-145 dB floor rather than exposing DSP numerical residue as a broad filled roof on the RX dBm scale. TUNE retains the wanted DC carrier; late RX datagrams cannot overwrite the TX display. RX spectrum/waterfall resumes automatically after the serialized unkey/restore boundary. `sunsdr_backend_test` covers TUNE plus every advertised modulated mode and remains loopback-only. |
| Native 2 m RX/TX | Implemented / on-air verified 2026-12-10 (repeater access, APRS via W4TTU-10) | The 2 m band is declared to the UI. HF↔VHF RX transitions use old Artemis's exact `0x1e/0x15/0x22/0x18/0x20/0x18` front-end sequence, NFM RX CONFIG, 92.5 kHz RX offset, and ANT1→rear A1 / ANT2→ADC-DAC mapping. Serialized VHF TX skips antenna re-emission and HF entry drive, primes the VHF setpoint, applies the post-MOX −1 kHz `0x09`, VHF 1/0.634 IQ calibration with a smooth unity backstop, and exact unkey/RX restoration. Fake-radio tests cover the full ordering and cannot contact hardware. 2026-12-10 live: 147.300 repeater opened with +600 kHz / 146.2 Hz CTCSS, and 144.390 APRS packets reached APRS-IS (see the 2026-12-11 section). |
| 312.5 ksample/s IQ | Done | `SunSdrStream.*`; validation, sequence, and decode tests. |
| Packet capture | Not used in this codebase | SunSDR protocol knowledge is ported from ArtemisSDR, which was developed from captured network traffic. |

## Receiver and DSP

| Feature | Status | Owner / notes |
|---|---|---|
| Frequency and primary/companion bundle | Done | Includes required primary offset and WFM exception. |
| CPAN | Done | WDSP shift inside its safe passband. |
| Full 312.5 kHz selection | Done with edge-follow | Full capture remains visible; selections outside safe 192 kHz DSP reach recenter hardware. Regression in `sunsdr_backend_test`. |
| RX modes | Done / corrected WFM audio requires live recheck | USB, LSB, DSB, AM, SAM, CWU/CWL, DIGU/DIGL, NFM, and broadcast WFM. SunSDR advertises WFM in each slice's radio-authoritative mode list and maps it to WDSP's native wide-FM detector rather than the narrow-FM path. WFM is explicitly receive-only, defaults to a symmetric 160 kHz passband, and exposes symmetric 80/100/120/140/160/180 kHz filter presets (180 kHz is the safe limit inside the proven 192 kHz host-DSP window). Its WDSP channel now rebuilds at the full 192 kHz host-IQ rate while WFM is active: the initial implementation left WDSP at the narrow modes' 48 kHz internal rate, aliasing the ±75 kHz broadcast deviation into noisy/garbled audio before the discriminator. Leaving WFM rebuilds back to the established 48 kHz narrow-mode chain. WDSP's pilot-controlled stereo decoder is preserved through the Sun slice mixer and AudioEngine seam: an end-to-end synthetic broadcast multiplex test proves independently encoded left/right tones remain separated after the decoder's 0.5-second pilot-lock interval; without a sufficiently strong 19 kHz pilot WDSP deliberately falls back to mono. The selected mode/filter participate in existing operating-state and per-band persistence; no new radio wire command or TX path is introduced. `sunsdr_backend_test` covers mode advertisement, WDSP selection/rate transition, receive-only capability, and 160/180 kHz filter geometry. Generation guards prevent stale delayed mode writes. Upstream conflict risk is localized to shared WDSP receive-rate selection/filter-preset presentation plus the SunSDR receive-mode table. |
| Filters | Done | Mode/sideband-aware WDSP passbands, including symmetric AM/DSB. |
| Tracking notch filters (TNF) | Implemented / live RF verification required | SunSDR now advertises manual TNF support and applies each notch in the existing host WDSP receive pipeline across RX1-A/B and RX2-A/B. Notches use stable session-scoped IDs, a truthful 200 Hz WDSP minimum width, a 6 kHz maximum, full-null depth, global bypass, move/resize/remove, reconnect clearing, and absolute-RF re-anchoring whenever either hardware center changes. The implementation deliberately adds no SunSDR wire command: ExpertSDR's native behavior is reproduced in Aether's host DSP using the already-proven Hermes-Lite notch seam. `sunsdr_backend_test` covers capability, create/clamp/edit/bypass/remove; `wdsp_channel_test` covers measured attenuation and RF-axis tracking; `hl2_notch_seed_test` covers replay/index integrity; `radio_capability_gating_test` covers UI capability gating. TNFs remain transient and are not persisted. Upstream conflict risk is confined to `SunSdrBackend` capability/DSP routing; no packet capture or new wire claim. |
| ADC overload badge and auto-attenuation | Implemented / offline verified; live check pending | The SunSDR wire reports no ADC overload, so the host detects it from raw 24-bit RX1 samples pinned at the rail (≥ 98 % full scale, before resampling). `StepAttenuatorController` (shared with the ANAN) runs the Thetis hysteresis counter and the Classic / Adaptive auto-attenuation on the four-position front-end selector (level = 3 − state: +10, 0, −10, −20 dB), ticked at 200 ms, never while keyed, with the operator's pick remembered per band. OVL badge in RX Controls; Radio Setup → Step Attenuator picks the mode and hold; persisted under `rfGain` (`autoAttMode`, `autoAttHoldSeconds`, `autoAttBands`), verbs `sunsdr.autoAttMode` / `sunsdr.autoAttHoldSeconds`. Tests: `step_attenuator_controller_test`, `sunsdr_backend_test` (clipped IQ → red → selector steps down → undo). |
| Neural noise reduction (NNR) and noise-stage placement | Implemented / offline WDSP verified; live listening check pending | With the vendored WDSP at 2.10 (`e27cc0f4`), each of the four host receive chains (RX1-A/B, RX2-A/B) runs WDSP's neural noise reducer (`nnr.c`) through ADSP → NNR (receiver selector and per-slice level) through `WdspChannel::setNoiseReduction` and `Hl2RxDsp::setNoiseReduction`; the slice's NR level maps onto the net's mask floor (`WdspChannel::noiseReductionMaskFloorDb`, -5 dB at 0 to -40 dB at 100, upstream's -25 dB at 57). Enable and level persist per slice under `rxDsp.noiseReduction`. Two radio-level preferences live in Radio Setup → Host Noise Reduction and persist under `rxDsp.nnrModel` / `rxDsp.noiseStagesAfterAgc` (extension verbs `sunsdr.nnrModel`, `sunsdr.noiseStagesAfterAgc`): the built-in model (small or large) and whether the noise stages (ANF and NNR together) sit before or after the AGC, the choice Thetis exposes as "NR/ANF before or after AGC". Audio-side NR2/NR4/DFNR are unaffected and stay after the chain. Owners: `WdspChannel.*`, `Hl2RxDsp.*`, `SunSdrBackend.*`, `RadioCapabilities.h` (`hasHostNoiseReduction`), `VfoWidget.*`, `RadioSetupDialog.cpp`. Tests: `wdsp_channel_test` (broadband reduction, tone retention, model and placement switching, exact pass-through when off), `hl2_rxdsp_test` (state survives a rebuild), `sunsdr_backend_test` (per-slice engage without a radio command, restore round trip). No wire protocol involved. |
| Slice audio level (AF), per band | Implemented / offline verified; live 2 m check pending | Since 26.9.3.26 (2026-09-28) each slice's audio level (the AF slider in RX Controls and on the VFO flag) is remembered per slice and per band, because a level set for HF SSB is far too loud for a full-quieting 2 m FM signal. `SunSdrBackend::applySliceAudioBand` runs wherever the band's squelch is re-applied: the band being left keeps the level it was left at, the band being entered recalls its own and the level is reported in the slice delta so the slider follows. A band never visited inherits the level the slice arrives with and owns it from then on. Pan and mute stay per slice. Persisted inside the existing `rx1Audio` extension key as `gainBands` (four maps, `txBandKeyForHz` key → gain 0..1); a pre-26.9.3.26 store has no map and its single `audioGain` is adopted by the band the slice is on. Owners: `SunSdrBackend.*`. Tests: `sunsdr_backend_test` (in-band tune leaves the level, 40 m / 2 m / 15 m independence, recall and delta report, inheritance, persistence, restore onto the restored band with bounds and validation). No wire protocol involved. |
| Squelch (SQL), per band | Implemented / offline WDSP verified; live 2 m FM check pending | Before 26.9.3.25 the SQL button and threshold slider only flipped a `SliceModel` flag: `IRadioBackend::setSliceSquelch` was never overridden by the SunSDR backend, so no gate ever ran on any band, 2 m FM included. Each of the four host receive chains (RX1-A/B, RX2-A/B) now runs WDSP's own squelch gates through `WdspChannel::setSquelch` and `Hl2RxDsp::setSquelch`: in NFM the discriminator-noise squelch (`fmsq.c`, threshold `10^(-2·level/100)`, the pihpsdr/Thetis law) and in every other mode the signal-level squelch (`amsq.c`), whose trigger is the same pre-demodulation bandpass output the S-meter reads. The slice's 0..100 level maps onto a dBm threshold (`WdspChannel::squelchThresholdDbm`, -150 dBm at 0, 1 dB per step, -50 dBm at 100) that the backend keeps on the S-meter's scale by handing the DSP the same calibration offset the meter uses (`Hl2RxDsp::setSquelchReferenceDb`, re-pushed from `updateSpectrumCalibration` whenever the front-end selector or meter trim moves). The gate follows the mode (`WdspChannel::setMode` re-selects fmsq/amsq) and survives a WBFM rate rebuild. **Per band, per slice:** the enable and threshold persist under the existing `rxDsp` client-settings domain as `rxDsp.squelchBands` (four maps, band key from `txBandKeyForHz` including `2m` and `GEN` → `{on, level}`), exactly like `autoNotchBands`; a band the operator never touched has the squelch OFF at the default threshold, so a squelch enabled on 2 m is never inherited by an HF band and each HF band keeps its own setting until changed there. Every band change re-applies the destination band's memory and reports it in the slice delta so the SQL button and slider follow the slice. Owners: `WdspChannel.*`, `Hl2RxDsp.*`, `SunSdrBackend.*`, `third_party/wdsp/include/aether_wdsp.h` (four squelch setters declared). Tests: `wdsp_channel_test` (open/closed by threshold, meter-reference shift, FM noise gate mutes carrier-less noise and passes a modulated carrier, mode return, rebuild replay, exact pass-through when off), `hl2_rxdsp_test` (state survives a rebuild), `sunsdr_backend_test` (per-slice engage without a radio command, level bounds, invalid-slice rejection, 2 m ↔ 40 m ↔ 20 m per-band independence and recall, restore round trip and malformed-entry rejection). No wire protocol involved. |
| Automatic notch filter (ANF) | Implemented / offline WDSP verified; live 40 m carrier check pending | SunSDR advertises `hasHostAutoNotch` and runs WDSP's own LMS adaptive notch (`anf.c`, 64 taps, delay 16, position 0 = after demodulation, before AGC) inside each of the four host receive chains (RX1-A/B, RX2-A/B) through `WdspChannel::setAutoNotch` and `Hl2RxDsp::setAutoNotch`. It is an on/off control with no level; the VFO DSP tab shows the existing ANF button in voice modes only (USB/LSB/DSB/AM/SAM) and the backend refuses CW/digital/FM so the notch cannot remove a wanted tone. The operator preference persists per slice and per band under the new `rxDsp` client-settings domain (`RadioStateMemory` ext key `rxDsp.autoNotchBands`); adaptive coefficients are never persisted and every reconnect starts with the notch off until the band preference is re-applied. Owners: `WdspChannel.*`, `Hl2RxDsp.*`, `SunSdrBackend.*`, `RadioCapabilities.h`, `VfoWidget.*`. Tests: `wdsp_channel_test` (107 dB single-tone / 56 dB two-tone suppression, broadband energy retained, mode gating), `sunsdr_backend_test` (per-slice independence, per-band recall, invalid-slice rejection, no radio commands emitted), `radio_state_memory_test` (`rxDsp` domain round trip). No wire protocol involved; no new protocol claim. Upstream conflict risk: the shared `RadioCapabilities`/`VfoWidget` DSP-visibility seam and the `ClientSettingsDomain` enum. |
| PC audio | Done / MOTU ASIO live RX verified; 26.9.3.21 rate-matching fix for the SunSDR RX chops awaiting the operator's listening check | Native IQ → matched I/Q 192 kHz resample → WDSP → Aether audio. SunSDR waits for every WDSP output block: the former non-blocking handoff could discard a whole 128-frame block, producing a phase discontinuity heard as a click whose magnitude followed signal amplitude. Live A/B testing restored clean strong-signal audio and reduced the worst measured raw block-boundary jump from 0.0213 to 0.0061. The UDP socket and complete RX1/RX2 IQ/audio path now run on the dedicated time-critical `sunsdr-rx` thread, and audio travels directly from that producer to the existing AudioEngine worker. Spectrum and waterfall FFTs run on a separate `sunsdr-display` worker with a bounded disposable queue, so neither GUI stalls nor expensive display work can delay the next received audio packet. Connection lifecycle, hardware PTT, and power telemetry cross back independently. Socket open/close and idle traffic are affinity-safe and shutdown joins both workers before destroying them; the native TX pacer retains the same socket descriptor and serialized TX controller. Shared WDSP control state and slice mixing are synchronized outside PortAudio's lock-free callback, while receive topology/view state is published as atomic real-time snapshots. All backend-owned audio families now use one direct seam route, with the RadioModel compatibility relay gated off to prevent double feeds. The former hidden SunSDR-only 80 ms AudioEngine floor was removed: it delayed every sample and could not protect a starving PortAudio callback; the selected output path's explicit target buffer is the single playout reserve. Every arriving RX audio block now immediately runs the existing AudioEngine drain into PortAudio's lock-free ring instead of waiting for a Windows Qt timer; the 1 ms timer remains only as a fallback for mixed and presentation-delayed sources, while QAudioSink retains 10 ms. The clock matcher now controls a smoothed queue centre with a callback-sized arrival deadband and interprets the configured target as the reserve remaining after a callback. The previous instantaneous controller mistook ordinary block-delivery sawtooth for a fast source and deleted 799 net frames during a live run that was already starving, directly manufacturing shortages. A partial PortAudio shortage continues from the last valid frame with a bounded decay and keeps the established reserve primed; a fully empty ring still re-enters safe prebuffering. Diagnostics expose produced/consumed frames, partial/empty starvation, and concealed frames independently. Reconnect additionally repairs parallel waterfall-history metadata capacity and defers replaced QRhi resources until Metal has finished prior frames. RX1-A volume, mute, and balance enter the existing radio/band operating-state document and are republished on reconnect. Windows PortAudio supports ASIO, WASAPI, WDM-KS, DirectSound, and MME with independent non-ASIO endpoints, channel selection, callback/ring/target-buffer controls, diagnostics, lock-free RX/TX rings, and smoothly interpolated clock matching. The inherited Artemis MOTU exclusion remains removed; MOTU Gen 5 ASIO live RX is verified. Every 48 kHz sink runs RN2/NR2/NR4/DFNR/BNR after the shared rate conversion; non-48-kHz sinks retain compatibility paths. Capture remains discarded until TX is armed and cannot manipulate MOX/PTT. Settings persist through `AppSettings`; Qt/WASAPI remains the default. No SunSDR wire fact changed and no packet capture was used. `sunsdr_backend_test` and `sunsdr_stream_test` cover backend/stream lifecycle and audio contracts; the focused stream target now links its required TX protocol dependency. Physical 512-frame sustained RX and non-ASIO host APIs require live verification. 2026-09-24 (26.9.3.19): occasional RX chops reported on SunSDR only. Root-cause candidate: `SunSdrStream` bound its IQ socket with the Windows default 64 KB receive buffer, about 34 ms of one receiver's 1210-byte datagrams at 1562.5/s (17 ms with RX2), while `sunsdr-rx` blocks inside WDSP per block; the ANAN client has asked for 4 MB since its first session and its sessions survive the same measured stalls (VST slow blocks to 62 ms, GUI stalls to 2 s). The stream now requests 4 MB, logs the granted size, and disables `SIO_UDP_CONNRESET` like `AnanClient`. Loss became visible: `aether.sunsdr.rx` (Info by default) logs one line per second in which datagrams went missing (per receiver, with the largest gap), were rejected, or a WDSP block produced no audio (`Hl2RxDsp::droppedBlocks`), and `aether.audio` logs the matching playout second (PortAudio partial/empty starvation, concealed frames, prebuffer re-entries, receive-cap trims, source underruns). The sequence tracker resyncs when RX resumes after MOX. `sunsdr_stream_test` covers the buffer request, per-receiver attribution, largest-gap reporting, and resync. Live result (26.9.3.19, 90 s): zero missing datagrams, zero starvation, so the socket was NOT the cause; the sink line showed the PortAudio clock matcher saturated (up to 188 one-frame repeats/s) with the ring at 0–13 ms, i.e. the SunSDR producer runs ~0.27% short of 24 kHz and each callback that finds under one block time-stretches it (`lowWaterStretches`), which is the chop. 26.9.3.20 adds 10 s rate lines per stage (`SunSDR RX: rate`, `RX sink: rate`). First sample: datagrams ≈1600/s (IQ plus 0x1F telemetry), resampled IQ into WDSP ≈191,200/s versus 192,000 nominal (−0.4%), WDSP 187 blocks/s, audio 23,936 frames/s. The shortfall is at or before the resampler, so the radio's true IQ rate versus the nominal 312.5 kS/s is the open question; ArtemisSDR-Next absorbs it with WDSP's variable-ratio rmatch (`StereoRmatchBridge`) whereas this path has a fixed one-frame-per-callback matcher. 26.9.3.21 measured it: over repeated 60 s QPC windows the radio delivers 1558.2–1559.4 RX1 IQ datagrams/s (311.7 kS/s, −0.20…−0.27%) with contiguous sequence numbers, telemetry 47.6/s, every later stage exact, MOTU at 48000.0/s. Moving the RX-idle stream to a dedicated steadily scheduled thread (Artemis `TxKeepaliveLoop` design; `SunSdrStream::runIdlePacer`, 195.31/s measured) did not change the delivery rate, so the radio's wire rate is simply under nominal and the fix is output rate matching. `PortAudioAsioPath` clock matcher now: integral bias from the smoothed occupancy error within ±4 callbacks of target (gain 0.0002/callback, bounded ±1 frame/callback, reset to 0 on a low-water hit while positive), 0.1× inner proportional inside the deadbands, up to 4 interpolated frames per callback, accumulator bounded. Live 3×60 s: after the start-up transient, windows 2 and 3 show low-water 0, starvation 0, ring at the operator's 512-frame target (~8–14 ms sampled at drain entry), bias −0.4…−0.7 frames/callback. Residual: one low-water dip every few minutes at a 512-frame target; the target is two callbacks against a 256-frame producer block, so 1024 frames is the recommended reserve for SunSDR. Operator listening check pending. Upstream conflict risk is localized to SunSDR receive scheduling, the reusable HL2 RX-DSP synchronization boundary, AudioEngine's PC-device seam, and MainWindow audio routing. |
| TX monitor (MON) | Implemented 2026-09-23 / offline verified; live on-air check pending | The Phone applet's MON button and level were stored per band but produced no audio: a host-modulated radio has no radio-side monitor stream. `SunSdrTxDsp` now owns a `TxMonitorTap` (`src/core/dsp/`) — the ArtemisSDR-Next MON loopback (`WdspTxChannel.EmitMonitor` → `MonitorDemod` → `SunSdrAudioDecimator` → `MonitorGate`): the 192 kHz TXA output IQ, after every TX stage, is demodulated per mode (real lane SSB/CW/DIG/DSB, envelope AM, phase derivative NFM), decimated 8:1 (63-tap Hamming sinc, 7 kHz) to 24 kHz, DC-blocked, scaled by the level and emitted on `audioFrameReady` in 10 ms blocks. The radio hands the hardware stream to TX for the whole MOX (`m_rxIqEnabled` false), so the RX bus is idle and no gate is needed. `AudioEngine::setTxMonitorRouting` (driven from `TransmitModel::micStateChanged`) keeps the duplex ASIO output open through TX and stops Stream Out mirroring the speaker feed while it is the monitor. TUNE is a DC carrier here and is not monitored. Tests: `tx_monitor_tap_test`, `sunsdr_tx_dsp_test` (`checkMonitorTap`). |
| Stream Out (OBS / virtual cable) | Implemented / offline mixer verified; live OBS capture check pending | Shared client-audio feature. `StreamOutputMixer` + `StreamOutputSink` (`src/core/`) mirror the final processed RX mix (tapped right after the speaker write, at the output-device rate) and the processed TX audio while keyed (24 kHz int16 final-monitor tap, gated on MOX) to a second push-mode `QAudioSink` on a selectable playback device such as VB-Audio CABLE Input, Float-then-Int16 with a 60 ms buffer and a 5 ms pump. Per-feed L/R r8brain SRC to the device rate, 250 ms drop-oldest FIFOs, gain in dB, mute, clamp; no allocation after prepare. Radio Setup → Audio → "Stream Out (OBS / virtual cable)" group (enable, device with refresh, Include my TX audio, Level -30..+10 dB); app-wide keys `StreamOutEnabled`/`StreamOutDevice`/`StreamOutIncludeTx`/`StreamOutGainDb`; `stream_out` endpoint in the audio diagnostics with drop/underrun counters. Test: `stream_output_mixer_test`. Design: `docs/architecture/audio-pipeline.md` ("Stream Out"). |
| Stream In (modem / virtual cable to TX) | Implemented 2026-12-01 / on-air verified 2026-12-01 on ANAN-7000DLE (same host-TX-audio path): VarAC 16.1.8 + VARA HF 4.9.1 ARQ sessions with VP9NM on 20 m incl. QSY, chat, AI gateway and BBS (VAC Line 1 out, Line 2 in, PTT via CAT). SunSDR2 DX on-air verified 2026-12-01: VARA HF ARQ connect + ping to N4SDN on 20 m twice, ring prefilled once per transmission (8 prefills, idle between; VAC idle floor measured -92 dBFS, hence the -60 dBFS idle threshold). fldigi/WSJT-X not yet exercised | VAC-style timing on both Stream Out and Stream In (sample rate Auto/44.1/48/96 kHz, device buffer 10-200 ms, ring buffer: Stream Out FIFO 50-1000 ms, Stream In per-transmission prefill 0-150 ms, default 60, kept under the SunSDR 32 x 5.12 ms TX queue; idle modem silence is not delivered). Capture twin of Stream Out, closing the Windows gap where a soundcard modem (VARA, fldigi, WSJT-X, ARDOP) had no way to deliver TX audio to a non-Flex radio. `StreamInputSource` (`src/core/`) opens a `QAudioSource` on a selectable recording device (Float-then-Int16, stereo-then-mono rungs, 60 ms buffer, 5 ms drain), converts to float32 stereo, applies gain (-30..+10 dB, clamped, non-finite to 0) and resamples to the 24 kHz seam rate. `AudioEngine::onStreamInputBlock` hands it to `feedDaxTxAudio()` — the TCI TX entry, so the mic steps aside, the voice DSP chain is bypassed, and on SunSDR it reaches `submitTxAudio()` via `txFinalMonitorPcmReady` (client-leveled, no ALC makeup) — only while the TX slice is DIGU/DIGL/DFM (`setStreamInDigitalTx`, driven from the slice-mode hook on every platform) and `hostModulation()` is true; otherwise the device is drained and discarded. NFM is deliberately excluded (voice on most radios). Never keys: keying stays with CAT/TCI/PTT through the serialized TX controller (Principle VI); `submitTxAudio()` drops audio unless keyed. An unknown device does NOT fall back to the default input (that is usually the real mic). Radio Setup → Audio → "Stream In (modem / virtual cable to TX)" (enable, device with refresh, Level, same-cable loop warning when Stream Out uses the identical device); app-wide keys `StreamInEnabled`/`StreamInDevice`/`StreamInGainDb`; `stream_in` endpoint in the audio diagnostics (gate state, delivered/discarded frames). Flex is unaffected (DAX2 owns its TX audio on Windows). No wire protocol change. |
| Built-in FreeDV RADE V1 (RX/TX) | RX verified on air 2026-12-01 (SunSDR2 DX and ANAN-7000DLE, W6GOK decoded); TX clean per log on ANAN (paced, 0 stalls, EOO sent), decode by another station pending; SunSDR TX recheck pending | RADE was Flex-only (receive from a DAX channel); activation declined on every other radio. On a backend that takes TX audio over the seam (SunSDR, ANAN, HL2, Icom) RADE now receives from the slice's pre-mute `sliceAudioFrameReady` (the slice itself is muted so only decoded speech is heard) and transmits through `sendModemTxAudio()` -> `submitTxAudio()`, the path Stream In and ArtemisModem already proved on air. EOO hold extended by 200 ms on seam radios to drain the host TX queue; Stream In stands aside for the whole RADE session. Flex DAX path unchanged. Follow-ups: seam TX audio is paced in real time from a 150 ms prefill (RADE bursts arrive every 120 ms and the host queues send silence on underrun); the pacer survives unkey so the EOO frame goes out; silent Main-stream blocks are dropped while RADE owns the speaker; the slice mute/mode/filter is restored on deactivate, on app close, and on next start via a recovery marker; RADE diagnostics log at warning level; activation steps are timed to catch a one-off 49 s UI freeze. |
| AGC mode/gain | Done | Controls WDSP and persists; distinct from preamp/ATT. |
| PortAudio TX capture rate | Fixed / live voice recheck required | The persistent PortAudio duplex path now prepares `TxVoiceProcessor` and the optional RADE resampler from the actual ASIO capture rate when TX is armed, matching the existing Qt capture contract. Previously the PortAudio path recorded 48 kHz in `m_txInputRate` but left the processor prepared for its startup 24 kHz assumption, so microphone samples were interpreted at the wrong rate and transmitted severely slowed and pitch-shifted. No SunSDR wire fact changed. |
| LP-500/manual power calibration | Implemented / automatic multi-band curves live verified; manual workflow requires live verification | A read-only TelePost LP-500/700 USB-HID service decodes average/peak/hold power, SWR, sensor channel, range and modes from the validated 64-byte reports (VID/PID `04D8:0001`). All HID enumeration, reconnect, read, and write calls run on a dedicated worker thread so a missing or slow USB device cannot stall the GUI/render loop. The in-app Peripherals display has been live-confirmed against the physical LP-500. A dedicated Power Calibration page supports either automatic closed-loop LP-500/700 measurement or operator-entered readings from any external wattmeter. Manual mode probes fixed drive steps, settles each carrier for three seconds, holds TUNE while watts/SWR are entered, and captures simultaneous SunSDR raw telemetry before unkeying. Both modes reject excessive SWR/power, unkey on every abort, restore frequency/Tune Power, validate monotonic points, and atomically replace only the selected band. The physical SunSDR2 DX multi-band schema-v4 curves measured during certification are bundled as the family standard and activate only when no radio/family override exists, giving clean installations identical correction on every platform. Complete profiles can also be atomically exported/imported; import validates first and merges without deleting unrelated bands. `Reset to SunSDR Standard` explicitly removes the connected radio's custom override and returns to the bundled baseline. SunSDR RF and TUNE setpoints on a calibrated band mean desired nominal watts through inverse interpolation; requests above the measured endpoint clamp to it. Calibration bypasses correction while probing raw drive. All TUNE intent remains serialized through `TransmitModel` and the SunSDR TX session controller. Since 2026-09-14 the whole workflow (page, watts-to-drive mapping, meter pass-back, the `txHardwareDrivePercent`/`tuneHardwareDrivePercent` verbs) is gated on `RadioCapabilities::hasHostTxDriveCalibration` + `txDriveCalibrationNamespace` instead of the family name, so the ANAN calibrates against its own per-MAC curves and the SunSDR's are never in the path. No packet capture or new SunSDR wire fact. |
| First-connect DSP preparation feedback | Implemented / needs clean-cache hardware verification | SunSDR emits named progress stages while its four client-side WDSP receive chains are prepared. A themed modal explanation is painted before FFTW enters a potentially long first-run planning call, reports the current receiver stage, and closes on success or every failure path. The cached wisdom remains machine-local and is deliberately excluded from portable settings backups. No protocol change. |
| PortAudio RX/TX transition | Fixed / live transition recheck required | Persistent duplex ASIO output is gated at the immediate local TX-intent edge, before SunSDR hands its hardware stream from RX to TX, with the later radio-authoritative TX state retained as a safety backstop for external keying. Intentional TX silence is not classified as an RX underrun; stale pre-key RX is discarded and playback re-primes from fresh audio after both intent and radio state return to RX. |
| ATT/preamp selector | Done | Four SunSDR front-end states. |
| Two HF RX antennas | Done | Correct SunSDR RX selector mapping. |
| S-meter/calibration | Done | Pre-AGC WDSP peak, radio anchor, persisted user trim. |
| Frequency calibration | Done / live verified 2026-12-07 | Host correction of the radio's reference error, the ANAN/HL2 contract: Radio Setup -> Calibration -> Frequency Calibration (`sunsdr` namespace, `freqcal.set` / `set_live` / `get`), stored per radio as `Calibration.freqErrorPpb` (family `sunsdr2dx`, radio serial), positive = clock fast. Applied once in `sunsdr::encodeFrequency`, so RX1, RX2, the RX topology steps and the TX carrier are all corrected; a change re-commands the receivers at once. Live on SunSDR2 DX: RADE read +30.5 Hz against the calibrated ANAN's 7-10 Hz on the same 20 m station; +1468 ppb moved it to +52.5 Hz, -1468 ppb to +11 Hz (98% in sync). |
| RX1 SubRX (A/B) | Done / live RX verified; TX-B RF verification pending | The backend advertises two slices on the existing physical receiver and gives RX1-B its own WDSP frequency, mode, filter, AGC, calibrated/smoothed S-meter, mute/gain/pan, and pre-mix per-slice audio. RX1-B existence and RX/audio state persist across restart; TX ownership and active keying state do not. Both demodulators consume the same authorized 312.5 kHz IQ capture (inner 192 kHz DSP window); tuning recenters them around their midpoint when necessary and refuses a separation that cannot fit. Slice lifecycle is backend-native rather than discarded Flex `slice create/remove` text. TX ownership can move between A and B, including from the VFO `SWAP` badge; every MOX/TUNE path remains serialized through the one SunSDR TX session controller, which takes the selected slice's carrier and mode and restores the shared RX center afterward. MINI-Pan follows the selected slice's filter geometry and assigned A/B/custom colour. |
| RX2 physical receiver | Implemented / live pan, tune and persistence verified; RX2-B and dual-audio listening verification pending | Add Panadapter executes the complete 29-step authorized Artemis stop/enable/state-sync/frequency/antenna/config/RX-tail transaction through a timer-driven state machine and publishes RX2-A on an independent pan. Receiver-tagged IQ is isolated into separate FFT, waterfall, resampling, WDSP, audio and calibrated S-meter state; receiver 1 cannot cross-feed RX1. Waterfall geometry is indexed per pan so RX2 rows retain COMP[1]'s center rather than inheriting RX1 framing. RX2-A and RX2-B each have independent WDSP tuning, mode, filter, AGC, calibrated S-meter and audio controls on COMP[1]'s shared capture; the backend enforces two slices per physical receiver and exposes all four supported slices. Their pre-mix audio preserves per-slice mute/gain/pan before joining RX1's established playback clock without blocking either IQ stream or double-feeding the sink. RX2 CPAN separately tracks slice frequency, COMP[1] IQ center and visual viewport: in-span tuning shifts only WDSP, while edge-follow or explicit pan dragging recenters COMP[1]. Non-Flex band recall resolves its target from the menu-owning pan, so an RX2 band button cannot tune RX1 merely because RX1 remains globally active. RX2 and RX2-B existence plus receive/audio settings round-trip through the Tuning-domain operating-state document, while TX/keying state does not. Removal performs the matching disable topology. Offline fake-radio tests prove both 29-command lifecycles, receiver-1 pan routing, RX2-B creation/tuning/limit/removal, TX ownership selection and persistence; live RX2-A creation and independent tuning have passed. Protocol evidence remains the authorized Artemis topology plus the radio's documented two-slices-per-receiver DSP model. |

| LP-500 canonical TX metering | Implemented / live comparison required | Fresh LP-500 live-peak watts and SWR become the canonical `MeterModel` values for all TX meter surfaces, automation and safety consumers; reflected watts are derived for directional displays. Radio telemetry resumes automatically when external reports stop. Calibration schema v4 records simultaneous raw SunSDR forward/reverse ADC counts and LP-500 watts/SWR at every point. Per-band piecewise interpolation corrects radio-only forward and reflected power, then derives SWR, strictly inside the measured ADC ranges; older drive curves remain readable and are never fabricated into directional calibration. |

## Panafall

| Feature | Status | Owner / notes |
|---|---|---|
| Guide line color pickers | Implemented / Windows and offline GUI verified | Display adds individual color swatches beside Noise line, AGC G line, AGC H line and Grid lines. RGB selections apply immediately to all pans and bands and persist in `Display.guideLineColors`; cancel leaves state unchanged, and Reset to Defaults removes overrides so the active theme supplies colors again. Existing G/H defaults migrate to `color.spectrum.agcThresholdGuide` and `color.spectrum.agcHangGuide`. Owners: `DisplaySettings`, `SpectrumOverlayMenu`, `SpectrumWidget`, `SpectrumPeakLabels` and theme resources. `app_settings_safety_test display-guide-widths-fold` and `spectrum_peak_labels_test` pass RGB round trips/invalid-input rejection and rendered guide colors/theme restoration. The canonical Windows build/deployment, theme-seed check, color ratchet and strict engine-boundary/test-registration checks pass. An isolated RX-only simulator GUI check confirms all four picker selections persist on OK, Cancel does not write, and Reset to Defaults clears all overrides. No wire protocol, tuning, RX/TX or band-state change. Shared display/theme code is the upstream conflict surface. |
| VFO side fold and guide thickness | Implemented / Windows build and offline single-slice verification passed | The VFO header’s `»` folds its controls into a narrow `«` restore tab at the right edge of its own panadapter, following the authorized ArtemisSDR-Next `MainWindow.axaml` interaction. Multiple folded slices receive separate tabs; the existing compact slice-badge mode remains independent. Display adds Noise line, AGC G line, AGC H line and Grid lines thickness controls (0.5–5.0 px); FFT Line retains its existing control. Guide widths apply to every pan and band, retaining existing defaults. `DisplaySettings` owns widths and per-slice fold preferences together in the existing nested Display document; neither band snapshots nor radio state change. Owners: `VfoWidget`, `SpectrumWidget`, `SpectrumOverlayMenu`, `SpectrumPeakLabels`, `DisplaySettings`. Tests: `app_settings_safety_test display-guide-widths-fold` passes round trip/range rejection; `spectrum_peak_labels_test` passes independent noise/G/H rendered strokes. The canonical full Windows build/deployment and strict engine-boundary/test-registration checks pass. RX-only simulator GUI checks prove folding to a 16 px right-edge tab, restoration, persisted folding across process restart, wheel-tuning suppression and immediate width editing. Multi-slice tab placement remains unverified because this simulator advertises one slice. No wire fact or protocol change. Upstream conflict risk: shared VFO/display widgets. Live RX smoke remains an operator check. |
| High-resolution panadapter | Done / live pan verified | Native 8192-point analyzer. During the GPU frequency-preview path, the band-plan row is refreshed as a narrow screen-space upload on every presented drag frame; this keeps newly exposed band segments visible instead of shifting a finite drag-start texture and exposing a transparent edge. Automated phaseful gestures captured the held mid-drag frame in both directions with the 40 m strip continuous. |
| Waterfall analyzer/history | Done, still tunable | Independent 131072-point overlapped analyzer; full-capture rows carry center/span metadata. |
| Pan/waterfall alignment | Done for reported cases | Ordered bandwidth/center transaction and zoom-edge fix in `RadioModel`; continue unusual CPAN/zoom regression testing. |
| dBm heat-map/palettes | Done, still tunable | Configurable dBm stops plus built-in presets. Exact visual parity remains a live-RF comparison task. |
| Averaging/FPS/peak hold | Done | Operator controls for pan averaging, rate, hold, and decay. |
| TX meter presentation: dual-needle S-Meter and cross-needle readouts | Implemented / offline render verified; live TX check pending | The standard S-Meter gains a fifth TX selection, `Power + SWR` (appended after the legacy four so persisted `txSelect` indices keep their meaning). While keyed it draws a red power needle (`color.accent.danger`) against the inner arc and a yellow SWR needle (`color.meter.gainReduction`) against the outer arc, which prints the SWR scale in place of S-units for the duration of the transmission; the readout row shows the watts on the left and `SWR x.x` on the right, each in its needle's colour. The cross-needle Power & SWR applet prints the forward and reflected watts beneath their graphs and grows the mask label to `SWR 1.50` while keyed; both are blank on receive, as the parked needles are. Placement lives in `cross-needle-v12.json` `readouts` (render-only; validated to sit on the mask). SunSDR note: the radio itself reports forward power only, so the SWR needle and readouts carry a real value only while the LP-500 feed is canonical; without it they show 1.0. Owners: `SMeterWidget.*`, `VuMeterSettings.cpp`, `CrossNeedleMeterWidget.*`, `CrossNeedleMeterGeometry.*`. Tests: `s_meter_geometry_test` (dual face differs from Power, both values spoken, unkey restores RX face), `cross_needle_meter_test` (readout text, formatting, mask pixels change on key), `vu_meter_settings_test` (fifth selection round trip). No wire protocol, no persistence schema change beyond the existing `txSelect` range. Upstream conflict risk: shared meter widgets. |
| TX telemetry evidence log | Implemented / awaiting the first live keyed capture | New `aether.sunsdr.tx` log category (info by default, listed in the Log Categories UI). While keyed it writes one line per second from the backend (`power telemetry: bytes, vhf, fwdAdc, revAdc, legacyWatts, txHz`) and one from RadioModel (`TX meter: band, curve, fwdAdc, revAdc, legacyWatts -> forward, reflected, published, directional`). Added because the S-Meter read ~25 W against an LP-500 showing 70 W on 40 m and nothing recorded what the radio was actually reporting; every software path (decoder identical to the authorized Artemis one, stored calibration identical to Artemis-Next's) yields ~75 W for the ADC the calibration recorded, so the live counts are the missing evidence. No wire change; no persistence impact. |
| Waterfall AGC/black level | Done, still tunable | Auto/manual black level, blanking, gain, rate, hold/drop, saturation guards. |
| MINI waterfall | Done / high-resolution live verified; signal-contrast recheck required | SunSDR MINI consumes the main waterfall's already-normalized, peak-preserved palette-index row at the 131,072-bin analyzer's native frequency resolution, then crops it around the active passband without interpolating final colour indices. The main waterfall retains display-sized history, so the higher-resolution latest-row handoff adds no retained-history growth. Operator-selectable persisted spans are ±2, ±5, and ±10 kHz. This removes both the former independent autoscale/growing-history flicker and the coarse blocks caused by cropping an already display-width-downsampled row. Live SunSDR comparison confirmed MINI detail is now at least as crisp as the main waterfall; its filter wash uses 10% opacity. MINI brightens only palette excursions above a per-row median-plus-knee signal threshold, replacing the flat 8/255 lift that also raised the background. Its right-click menu independently controls zoom and persists Normal (off), Bright, Brighter (default), or Maximum signal contrast in the feature's single `MiniPan` settings object. Changing contrast clears previously transferred rows so the new level is visually consistent immediately. `mini_pan_widget_test` covers both settings, categorical palette re-slicing, native-row history, boundary clearing, background preservation, signal lift, and saturation. No radio protocol behavior changes; upstream conflict risk remains localized to the shared MINI presentation/settings path. |
| Vertical scale and CPAN view | Done | High/low levels persist; selection need not center unless edge-follow requires it. |
| Artemis-style click landing preview | Done / visual recheck required | `SpectrumWidget` now previews the tune-step-snapped dial with the active mode/filter's full-width translucent cyan passband, edge lines, exact `MHz.kHz.Hz` cursor label, and DRM reference offset. Click and double-click tuning share that calculation, so the preview cannot disagree with the selected frequency. The committed active VFO is an unambiguous theme-token red line across spectrum and waterfall. The guide remains operator-toggleable and now defaults on for a fresh settings profile; existing explicit preferences are preserved. Pointer ownership is focus-safe: the guide is drawn only while Aether's main window is active, no modal/popup menu owns input, and the spectrum itself is actually beneath the cursor, so the QRhi recovery poll cannot see through Settings or another menu. No radio protocol or persistence-domain change; upstream conflict risk is localized to shared spectrum overlay rendering and click mapping. |
| Artemis-style peak labels | Done / live visual recheck required | The 2D panadapter labels up to 10 strongest visible local maxima with their displayed dBm values. Detection runs on the same peak-preserved, spatially smoothed pixel trace that is rendered, rejects signals below the measured noise floor +6 dB, requires 1.5 dB local prominence, and deconflicts nearby peaks before strength ranking. A transparent mouse-pass-through child overlay updates independently of the QRhi static texture, avoiding full-screen overlay uploads at FFT cadence. Display → Peak Labels selects 0–10 (10 default; 0 off); the value persists per pan and band, participates in band recall and both clone operations, and uses existing theme tokens. `spectrum_peak_labels_test` pins threshold/prominence/spacing/count behavior and `bandstack_scoped_test` pins persistence. No radio protocol change; upstream conflict risk is localized to shared spectrum/display settings and `BandSnapshot`. |

## Persistence, builds, and optional DSP

| Feature | Status | Owner / notes |
|---|---|---|
| Last operating state | Done | Frequency, mode, filter, AGC, antenna/front end, step, span/center/range, calibration, and primary/companion RX audio volume, mute, and balance. |
| Per-band state package | Done / expanded display recall live verified | `BandSettings`, `RadioStateMemory`, `RestoredRadioState`; tests cover band scoping and round trips. Client-memory pans now capture every Display-panel change with a short per-pan debounce, including horizontal/vertical zoom, pan position and the spectrum/waterfall split, flush every current pan before shutdown, and restore the current band's complete display snapshot at startup. The persistence listeners are deliberately installed after `wirePanadapter()`'s duplicate-wiring cleanup; placing them before that guard silently disconnected the entire package. Band recall reapplies FFT and waterfall rates through `requestPanDisplayRates()` as well as the widget, preventing a backend status echo from replacing the recalled Waterfall Rate with 100. The snapshot also carries the previously omitted waterfall blanker, auto-black source, and background controls. `Clone to all Pans & Bands` applies the source Display/zoom package to every open pan and every scoped band in one atomic document mutation while preserving each band's frequency, center, mode, filters, AGC, antenna, and tuning step. Live SunSDR verification proved immediate atomic writes for Waterfall Rate 39, FFT FPS 31 and Waterfall Gain 87, plus exact Waterfall Rate recall across restart. SunSDR publishes restored RF Power, Tune Power, TX filter, mic gain, monitor, and processor values back into the UI; connect no longer overwrites restored drive with a stale model default, and Tune Power persists without keying TUNE. Active MOX/TUNE are never stored or restored. `bandstack_scoped_test` pins the expanded atomic document. Persistence impact is confined to the existing scoped `BandMemories` document; upstream conflict risk is localized to shared MainWindow band/display wiring, `SpectrumWidget` settle notification, and `BandSnapshot` serialization, with no new SunSDR wire fact. |
| VUDU/ESSB DSP persistence | Done | TX/RX EQ, Gate, Compressor, De-esser, Tube, PUDU/ArtemisVoice, TX Reverb, final limiter, chain ordering, RN2 mic preamp, and the host TX/RX eight-band graphic-EQ enable/bands commit atomically when edited and restore before use. Master BYPASS is transient and no longer overwrites saved stage-enable choices. Initial SunSDR PROC status cannot replace the restored host compressor; only explicit operator PROC intent may do that. Covered by `client_dsp_persistence_test`. |
| Canonical Windows build | Done | `rebuild-and-launch.ps1` and `.sh`; reusable `build-windows`, one external output directory. `-Target` builds focused tests. `launch-artemissdr-nxt.ps1` and `.sh` start the existing deployment without rebuilding and optionally restart it. |
| Windows crash evidence | Done (26.9.3.28, 2026-09-30) | `src/WindowsCrashHandler.*`, installed from `main.cpp` once the log is open. An unhandled SEH exception, `std::terminate`, `abort`, a pure-virtual call or a CRT invalid-parameter report writes `crash-<timestamp>.dmp` beside the logs (dbghelp loaded on demand; stacks, referenced memory, data segments, thread info) and appends one synchronous line to the active log (`aether.crash: <kind>: code, address, module+offset, thread, version, minidump path`), then lets Windows finish as before. No heap, no Qt in the handler; a fault while reporting is not re-entered. Added because a tester's launch-with-radio-on crash left no evidence: the async log writer flushes every 250 ms. Not testable without crashing; verified by a deliberate access violation in a scratch build. |
| NR4/DFNR runtime packs | Done | `DspRuntimePack.*`; see `docs/DSP_RUNTIME_PACKS.md`. |
| Native-rate client NR | Implemented / RN2 live verified; NR2, NR4, DFNR, and BNR live recheck required | Every Windows 48 kHz sink now runs RN2, NR2, NR4, DFNR, and NVIDIA BNR after the single shared output-rate conversion. This removes the neural filters' former 24→48→24 kHz detours and halves NR2's 1024-sample analysis window from 42.7 ms to 21.3 ms. Non-48-kHz sinks retain the established 24 kHz compatibility paths. Active filters rebuild under the DSP lock when the output device rate changes; auxiliary Kiwi states use their existing off-thread reconstruction. RN2 has been live-verified on MOTU Gen 5 ASIO. No wire fact, persistence key, or TX behavior changed; upstream conflict risk is confined to the shared AudioEngine client-DSP/output seam. |
| TX | TX4 certification in progress; live TUNE/frequency/10 W and microphone-audio anchors passed | TX0-TX3 remain covered by the offline suites. The physical backend publishes its sole slice as TX with ANT1→A2, exposes Aether's Phone-applet TX Low/High Cut controls, and routes UI MOX/TUNE through the serialized controller. Reclaimed Slice A objects now receive the neutral backend-intent wiring before reuse; previously the mode control could update only the UI after reconnect while SunSDR TX retained the restored mode (observed as LSB-only TX). The generic `CW` selection now follows the RX convention and configures CWU TX, while both visible `FM` and `NFM` selections configure the evidenced NFM TXA path instead of rejecting TX entry. UI MOX, CAT PTT, and JTDX/WSJT-X TCI-audio PTT are admitted in DIGU/DIGL as well as phone/CW modes; the former generic voice-only preflight rejected the digital modes before SunSDR could see the key request even though its TXA path supports them. MOX consumes Aether's selected PC microphone from the canonical 24 kHz seam, converts it to WDSP TXA's required 48 kHz input (96 kHz DSP/192 kHz IQ), performs anti-aliased SunSDR wire conversion, and uses a lock-free queue feeding the exact TX pacer; physical-backend loopback at the real seam rate proves submitted microphone PCM produces non-zero paced IQ in every advertised TX mode and each release restores RX. Producer queue saturation drops the newest audio packet without falsely invoking the underrun/unkey safety path. Recurring port-50002 power telemetry now drives Aether's forward-power meter in calibrated Watts, including the measured 40 m curve. Reverse ADC is deliberately not displayed as SWR because authorized Artemis evidence identifies it as an uncalibrated voltage reading, not a ratio. TX ports Artemis's connected UDP 50002 socket, post-MOX IQ gate, high-resolution waitable timer, MMCSS Pro Audio priority, 1.5 ms spin, absolute QPC schedule, and synchronous send. Loopback averages 5.120 ms and proves no pre-MOX `0xFD`, exact entry/exit, and RX restoration. Live dummy-load TUNE at 7.299 MHz is frequency-correct, narrow, and stable; measured output is approximately 1.7 W at 2% and 10 W at 10%. Live PC microphone modulation has also been confirmed; the full mode/audio-quality matrix remains. |

## Verification targets

### ASR CUDA portability (2026-09-08)

The shared Whisper build now selects CUDA targets 75/86/89 before compiler
detection; the canonical Windows script also replaces stale single-target
cache values. This corrects the installed RTX-4090-only payload aborting on
the laptop's Quadro RTX 5000 after Large v3 loads. Crash dumps identify
`ggml_cuda_compute_forward`; inspection of the installed binary found all
138 PTX modules targeting `sm_89` on an `sm_75` host. No radio protocol,
audio routing, or operator settings change. Owners: `CMakeLists.txt`,
`rebuild-and-launch.ps1`; verification uses `asr_whisper_backend_test` with
real Large v3 audio and optional auto-detect/English translation. Both modes
passed on the physical Quadro's CUDA0 backend using an 11-second offline JFK
speech fixture (confidence 0.92). `cuobjdump` confirms 138 native kernels for
each of 75/86/89 in the linked test executable. Engine, segmentation, GPU
probe, speaker clustering, and real ONNX speaker embedding tests passed; the
speaker test requires the pinned ONNX DLL beside the executable so Windows'
older system DLL cannot shadow it. The full canonical Windows build and
deployment passed with NR4 and DFNR enabled. The deployed executable also
contains 138 native kernels per target and passes an isolated `--config path`
startup check with its bundled ONNX, QtKeychain, and CUDA libraries. The
operator confirmed live radio ASR works with the original configuration on
the Quadro. Execution on the RTX 4090 remains an operator check; only the
Quadro was physically available for inference validation.
Upstream conflict risk is localized
to shared CUDA build configuration. Fresh-clone QtKeychain setup now checks
the library and runtime as well as its tracked CMake metadata.

The root `rebuild-installer.ps1` packages the canonical Windows deployment
after rebuilding it, stages the MSVC/OpenMP runtimes, and runs the existing
dependency and DPI manifest audits. Inno Setup accepts the canonical payload
path and maps `AeatherSunSDR.exe` to the established installed `AetherSDR.exe`
name for shortcut/upgrade continuity. Installer artifacts and SHA-256 files
remain outside Git under the canonical output parent's `installers` directory.
The canonical builder waits for its synchronous CMake wrapper rather than all
descendants, preventing MSVC's persistent `vctip.exe` helper from blocking
deployment after linking has already finished.

Since 26.9.3.30 a CPU-only variant exists for testers without an NVIDIA
GPU: `rebuild-installer-cpu.ps1`, or `-NoCuda` on `rebuild-and-launch.ps1`
and `rebuild-installer.ps1`. It is a separate link (`ENABLE_ASR_CUDA=OFF`,
`ENABLE_ASR_VULKAN=OFF`) in `build-windows-cpu`, deployed to
`output\AeatherSunSDR-cpu` and packaged as `...-Windows-x64-cpu-setup.exe`,
because cuBLAS is a static import of the CUDA executable and cannot be
stripped from the installer alone. `check-deploy-dependencies.ps1` accepts
`-ForbiddenImports` and the CPU variant fails to package if any image still
ships or imports a CUDA runtime DLL. The canonical CUDA build and installer
are unchanged. The builder now stops only application instances running from
the deployment it replaces.

- `sunsdr_protocol_test`, `sunsdr_stream_test`, `sunsdr_transport_test`
- `sunsdr_backend_test`
- `sunsdr_tx_protocol_test`, `sunsdr_tx_session_test`,
  `sunsdr_tx_stream_test`, `sunsdr_tx_dsp_test` (TX0-TX2; structurally offline)
- `client_dsp_persistence_test` (complete TX/RX VUDU save/restore and transient-bypass contract)
- `fft_heat_map_test`
- `bandstack_scoped_test`, `radio_state_memory_test`

Example:

```powershell
.\rebuild-and-launch.ps1 -Target sunsdr_backend_test -NoLaunch
.\rebuild-and-launch.ps1
```

## Architectural debt and tracking rule

The radio supplies 312.5 kHz while the proven Aether WDSP path receives 192
kHz. Edge-follow guarantees audio for full-view selections. A native-rate
Artemis-shaped replacement was tested and rejected because it did not preserve
intelligible demodulation in this backend; do not revive it without a hardware
A/B test that first proves voice recovery and block continuity.

Every material SunSDR commit must update this ledger with behavior, owners,
tests/live verification, persistence impact, upstream conflict risk, and the
evidence level of any new protocol claim.

## Connect-time DSP preparation off the GUI thread (26.9.3.29)

`SunSdrBackend::connectRadio` used to configure the four `Hl2RxDsp` chains
synchronously. Each `WdspChannel::open` measures FFTW plans (WDSP hardcodes
PATIENT) on a machine whose wisdom cache does not yet hold them, and the
cache (`%LOCALAPPDATA%ethersdr\wdsp-fftw-wisdom`) is exported only at the
end of a completed open. Cold cost measured 21 s on the reference i9; an old
desktop takes minutes, during which Windows reports the application as not
responding. A tester's "crashes on launch when the radio is on" fits this
exactly: kill the frozen window, no wisdom written, same freeze next launch.
`connectRadio` now computes the config and runs the four configures on
`m_dspSetupThread` (progress posted to `dspSetupProgress` through the event
loop, so the ApplicationModal setup dialog paints); the completion posts back
to the backend thread and calls the new `openSession(request)`, which is the
former second half unchanged: control and IQ sockets, counters, notches, AGC,
Start. Protocol timing is therefore unchanged or tighter (the sockets no
longer sit open through the planning). A fifth, non-fatal stage runs
`configureTxDsp()` on the worker so the transmitter's FFTs are planned and
exported before the first key (`prepareAndFlush` still rebuilds the TX chain
per MOX, now from warm wisdom); a mode the transmitter cannot take only logs. A `disconnectRadio` during the
preparation bumps `m_dspSetupGeneration` and requests stop; the worker's
completion sees the stale generation and returns. A reconnect while an
orphaned worker is still inside a plan reports an error instead of blocking.
The destructor joins the worker before any member is destroyed.
`MainWindow`'s `dspSetupProgress` handler no longer calls `processEvents()`.
Owners: `SunSdrBackend.*`, `MainWindow.cpp`. Tests: `sunsdr_backend_test`
(connect sequence already waits on the event loop, passes). The worker plans
under `WdspChannel`'s `g_setupMutex`, the same lock `Hl2Backend` holds when it
builds its chains on its I/O thread, so the two never plan concurrently. HL2
already did this off-thread; ANAN's per-slice `configure` (`AnanBackend_Rx`)
should be checked for the same freeze on a cold cache. No wire change.

## TX silent 15 s into an over: RX liveness watchdog (26.9.3.27)

Shared audio engine, affects SunSDR and ANAN alike; found on the SunSDR
2026-09-30. `SunSdrBackend::prepareAndFlush` clears `m_rxIqEnabled` for the
whole over, so `AudioEngine::processRxAudioData` (which restarts the #1411
liveness clock) is not called while keyed. Since 26.9.3.12 the liveness
watchdog really restarts the PortAudio stream, and 15 s after MOX it did:
`stopRxStream()` destroys the persistent duplex `PortAudioAsioPath`, which is
also the microphone (`m_asioTxActive`, `m_micDevice`), and `startRxStream()`
brought the sink back without the capture. `submitTxAudio` stopped arriving,
the pacer sent silence (by design), the radio stayed keyed with 0 W, and
because `MainWindow` arms host-modulated capture once on
`connectionStateChanged`, every later key was silent until restart. Log
evidence: telemetry ≥ 0.5 W 14:53:28–14:53:41, `no audio data received for
15003 ms, restarting RX (#1411)` at 14:53:42.600 (MOX at 14:53:27.600), no
second `ASIO TX capture armed` line on the re-key.

Fix in `AudioEngine`: the liveness watchdog holds its clock at zero while
`m_transmitting` or `m_radioTransmitting` is set (both driven from the MOX
edges in `MainWindow_Session`), so the budget starts at unkey; and a PortAudio
RX restart with capture armed sets `m_asioTxRearmPending`, which
`startRxStream()` consumes by calling the full `startTxStream()` (rate and
voice-strip preparation follow the new stream). `stopTxStream()` and an
explicit `startTxStream()` clear the flag. The SunSDR TX session controller,
pacer, and wire protocol are untouched. No unit target covers `AudioEngine`'s
device path; verification is the on-air check (key for > 20 s, RF must hold,
re-key must modulate). Live-confirmed on the SunSDR 2026-09-30 (KK68).

## RX start-up latency: ring fill budget and source catch-up (26.9.3.24)

Shared audio engine, affects SunSDR and ANAN alike. `AudioEngine`'s RX drain
now fills the PortAudio output ring through
`PortAudioAsioPath::outputBytesFillBudget()` (target plus two callbacks of
headroom, `outputRingFillBudgetBytes` in ReceivePresentationSync.cpp) instead
of `outputBytesFree()`, whose padded 16384-frame capacity had been absorbing
the whole start-up backlog (341 ms queued, 90 s of one-frame slips to drain).
Audio queued at the source beyond the presentation reserve plus 60 ms is
trimmed once to reserve plus 15 ms (`receiveSourceCatchUpTargetBytes`),
counted with the cap trims and logged. The 26.9.3.21 clock matcher is
unchanged. No wire change; pure helpers covered by
`receive_presentation_sync_test`. Listening check on the SunSDR pending.

## One settings scope per radio (26.9.3.23)

`ConnectionPanel::prepareSunSdrEndpoint` now sends the existing discovery query
(`sunsdr::discoveryQuery`, control port 50001) to the bridge endpoint and keys
the connection by the serial in the reply, the identity LAN discovery uses, so
a bridge session shares the radio's TX profiles, operating state, band memories
and calibration. No answer within 600 ms keeps `sunsdr-bridge:<addr>`; on a
later resolved connect `RadioSettingsMerge::absorb` folds that scope into the
serial's (see the ANAN ledger for the rules). No wire change; shared regression
in `radio_settings_merge_test`.

## Host TX profile MIC level shown on restart (26.9.3.22)

On connect `RadioModel::publishCapabilities` applies the saved host TX profile
through the TransmitModel setters and only then emits `capabilitiesChanged`, so
the Phone/CW applet repainted the MIC slider while it still believed the inputs
were selectable and showed the client PcMicGain instead of the profile's mic
level; the backend's first `TransmitDelta` matched the model exactly and
repainted nothing. The applet now repaints from the model on every
selectable-inputs edge. No wire change; `phone_cw_mic_gain_authority_test`
covers the connect-time order. SunSDR keyer settings already persisted (Cw
domain); the ANAN now declares the same domain.

## Shared host power-meter precision (26.9.3.3)

Backend meter values now retain their floating-point units rather than being
rounded down through a qint16 wire representation. ADC-calibrated telemetry
never falls back to potentially obsolete factory-watt anchors outside the
measured ADC range; native telemetry remains the fallback. Calibrated pair SWR
owns its sample until the next native forward sample or freshness expiry.
Drive curves and SunSDR wire behavior are unchanged. Shared regression coverage
is in `tx_power_calibration_test` and `meter_model_test`.

## NNR controls and host noise blanker (26.9.3.5)

NNR now lives in ADSP, retaining the existing per-slice enable/level state and
radio-level model/AGC-placement preferences. NB stays under VFO DSP. SunSDR
now advertises and applies the existing WDSP impulse blanker independently on
all four receive chains, persisting enable/level under `rxDsp.noiseBlanker`.
This is host processing and introduces no radio wire commands.

Verification: `gui_nested_lifetime_test`, `sunsdr_backend_test`,
`hl2_noise_blanker_test`, and `anan_backend_test` passed. They cover independent
NNR control state, VFO visibility, NB restore/clamping, and live backend setters
against a loopback fake radio. Physical-radio listening checks remain pending.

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

The status-bar Network field and Network Diagnostics read "Off" with flat
charts on SunSDR because the backend never published
`IRadioBackend::LinkStats`; `RadioModel::evaluateNetworkQuality()` returns
early when no transport is measured. `SunSdrStream` now keeps session RX/TX
byte totals (TX: RX-idle stream and `sendTxDatagram`; the native TX pacer's
datagrams are added by the backend), accepted datagrams, sequence-gap loss and
a one-second delivery-gap window (`LinkGapWindow`, the HL2 arithmetic), and
emits them once a second from `sunsdr-rx`. `SunSdrBackend` mirrors them onto
the main thread and publishes `linkStatsUpdated` every second from the first IQ
frame until disconnect (`reported`, and `alive` when datagrams arrived since
the previous tick). RTT stays -1 (not measured): the stream has no
request/response exchange. Feeds the existing scorer, so sustained loss can
engage the adaptive frame-rate throttle as on HL2/Flex. No wire change. Tests:
`sunsdr_backend_test` (publication, gap/endpoint/TX bytes, five-datagram loss,
silent link not alive, not reported after disconnect). Live check pending,
including the heartbeat while keyed.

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
SunSDR rows: RX1 IQ, RX2 IQ (once it has carried IQ), Telemetry (unsequenced).
`sunsdr_backend_test` checks the per-stream counts and loss. Live check pending.

Transmit: `LinkStats::TxPath` is counted lock-free in the TX pacer thread
(`TxPathCounters`) and published with the link tick (`TxPathPublisher`):
keyed state, datagrams sent and per second against nominal, datagrams sent as
silence because the TX audio queue was empty, late restarts (the pacer fell
more than one packet behind and `advance*Deadline` resynchronised), worst send
lateness in the last second, and send failures. Shown in a new Transmit panel
in Network Diagnostics (non-Flex only). No wire change.
SunSDR nominal is 195.3125 TX datagrams/s. Round trip: `SunSdrTransport`
stamps the 2 s session keepalive (0x18) and state repeat (0x5A), already sent
unacknowledged, and times a matching command reply within 1 s; RTT is published
while a reply is under 6.5 s old, else -1. Nothing extra is sent. Whether the
SunSDR2 DX answers these is unverified: the support log records the first
measured round trip, or once that six probes went unanswered. Tests:
`sunsdr_backend_test` (echoing fake radio: RTT timed; TX path measured,
195.3/s nominal). Live check pending.

Live, SunSDR2 DX, 2026-12-03: the radio does not answer the keepalive or state
repeat ("no reply to 7 keepalive/state-repeat datagrams"), so RTT stays not
measured on this radio. RX at 23.9 kHz with 0 ring starvations and 0 IQ lost;
TX audio held 24 kHz through each key-down, 2-4 silence-padded packets at key
start, worst send lateness 422 us. The same session showed the throttle reach
Poor across a MOX: while keyed only telemetry reaches the IQ socket, so the gap
window measured the handover, and at unkey a stale pre-key datagram consumed the
explicit resync so the jump read as 30657 lost datagrams. Fixed: a receiver
silent for more than 250 ms resyncs on its next datagram instead of counting the
jump as loss (`SunSdrStream::kStreamPauseResyncMs`; `sunsdr_stream_test`), and
`LinkStats::rxPaused` (keyed plus 2.5 s) keeps the scorer from judging the link
by delivery jitter while the stream is handed to TX; diagnostics show "paused
(TX)" for the IQ timing rows then. Live re-check, SunSDR2 DX, 2026-12-03
12:18-12:21: two MOX periods (13 s, 12 s) with no adaptive-throttle engagement,
"missing RX1/RX2 0/0" at unkey, Audio Health "paused (TX)" for RX rate and gap,
TX audio 23.9 kHz, 2 silence-padded packets, worst send lateness 819 us.

The passive keepalive/state-repeat timing is removed (`SunSdrTransport` is back
to its v1.0.1 form): the radio never answered it.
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
echoes on Windows. Live check pending.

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
