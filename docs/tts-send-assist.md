# Send Assist

Send Assist renders typed text or one of eight macros as speech. Click **TTS**
in the status bar to open its dock beneath the active waterfall. Choose a voice,
type the over, and use **Preview** to hear it locally. Preview never requests PTT.
**Speak** (or Enter in the text field) requests transmit after the first sentence
starts arriving; Shift+Enter inserts a newline. A macro button speaks its saved text.

Transmit requires a connected, TX-capable host-audio backend, a voice-mode TX
slice, and the PC microphone capture path running. Rendered mono speech is
resampled to 48 kHz and replaces the microphone before the existing TX strip,
limiter, MON tap and backend audio submission. The test tone still takes priority.
The radio/backend owns the actual TX transition; Send Assist uses TransmitModel's
PTT request path and adds no radio commands or capability enablement.

**Stop**, an external unkey, disconnect, loss of capture, or hiding the dock ends
the over and clears pending speech. A five-minute limit also stops the over.
Speech is requested one sentence at a time and streamed in PCM chunks; silence
replaces the microphone if synthesis temporarily falls behind. A slow server can therefore leave silent gaps. Speak and
macro buttons are marked as TX-keying controls for the automation bridge.
No active playback/PTT state is saved or restored.

## Ham pronunciation

Q-signals use explicit spoken letter names, including `QRZ → cue ar zet` by
default. Callsign Z remains Zulu. Common modes, reports and attached units are
prepared separately so FT8, Q65 and 100W are not mistaken for callsigns.
Use **Settings → How text is spoken → Pronunciation overrides…** for exact
`TOKEN = spoken words` choices, then check them with **Preview**. See
[the pronunciation guide](tts-pronunciation.md) for examples, sources and limits.

## Voice library

Open **Send Assist settings** (gear) and **Refresh**. The supplied server lists
nine Qwen3-TTS presets and six starter voice descriptions. **Design…** saves a
voice description; **Clone from file…** accepts a reference recording; **Record
my voice…** captures 20 seconds from the host TX monitor tap without requesting
MOX. PC TX capture must be running. **Preview** in the library plays a sample
locally. **Styled copy…** creates a named variant; **Delete** removes a custom
voice. Built-in presets cannot be deleted.

Only clone your own voice or a voice whose speaker has given permission. There
is no waterfall/RX cloning path. Test fixtures use generated speech, not recordings
of other operators.

Qwen presets and designed voices accept delivery instructions; speed is mapped
to a slower/faster instruction rather than an exact time multiplier. The Qwen
clone API and Chatterbox do not apply the saved style/speed instructions in this
version. Designed voices are prompt-driven, so identity can vary between renders.
Chatterbox is available for reference-based voices through the server API
(`engine=chatterbox` at clone creation or `model=chatterbox` for a cloned voice).
It is not an automatic replacement for Qwen preset/design voices.

## Local WSL service (verified on RTX 4090)

The CUDA runtime and model cache are external to Git. Keep adequate host-disk
space: this checkout requires at least 30 GB free on C: before builds, and model
staging needs additional room. Do not remove existing model caches to recover
space without the operator's agreement.

```bash
bash tools/canary/setup_tts.sh
HF_HOME="$HOME/.cache/aethersdr/huggingface" \
  "$HOME/.local/share/aethersdr/tts-qwen-runtime/bin/python" tools/canary/tts_server.py
```

The server binds only `127.0.0.1:17865`. The panel's voice row carries a
service light and a **Start TTS** button: grey while the first probe runs,
red "TTS: down" or "TTS: failed" (Start enabled, the reason in the tooltip),
amber "starting…" / "loading…" while the WSL process comes up and the model
loads, green "TTS: ready". The controller probes `GET /health` every 30 s
while ready, every 15 s while down and every 3 s while a launch is pending,
so a service that dies with a WSL restart shows red within half a minute.
Speak or Preview against a down local service starts it instead of failing
and asks you to try again once the light is green; nothing is queued and
nothing keys. The service is not started at app launch. **Start TTS** and the
settings dialog's **Start local service** run the same launch: `wsl.exe` with
this WSL path from the deployed `canary` scripts. It runs setup when the primary Python executable or the accelerated inference
package is absent. If a previous setup was interrupted,
rerun setup explicitly; an existing interpreter does not prove all its packages and weights are complete. The managed launch is Windows/WSL; Linux operators can
start the same script themselves and configure its URL.

Runtimes: `~/.local/share/aethersdr/tts-qwen-runtime` and
`tts-chatterbox-runtime`. Qwen3-TTS 1.7B CustomVoice, VoiceDesign and Base use
separate models. Chatterbox Turbo uses its own Python/Torch environment.
The preset model is loaded and CUDA graphs are warmed at service startup.
Wait for the Qwen engine to report ready. Design/clone model switches still pay
a cold load/warmup; only one Qwen model is retained to bound GPU memory.
Worker requests time out after 180 seconds; client requests allow 210 seconds.

Voice JSON and reference WAVs live under `$AETHER_TTS_SHARE/tts-voices`
(default `~/.local/share/aethersdr/tts-voices`); `AETHER_TTS_VOICES` overrides
that location. `HF_HOME` controls the weights cache. Preserve these files to keep
custom voices. The app's settings database contains voice IDs, not model weights.

## Low-latency inference and streaming

The Qwen worker uses the MIT-licensed
[faster-qwen3-tts 0.3.2](https://github.com/andimarafioti/faster-qwen3-tts/tree/a70afc0f81f7f5f8801c3227968f1102f43f211c)
CUDA-graph implementation (external Python dependency, not vendored code),
with the existing Qwen 1.7B weights and Ryan voice unchanged. The runtime pins
`qwen-tts==0.1.1`, `transformers==4.57.3`, and `faster-qwen3-tts==0.3.2`;
newer releases that require Transformers 5 are not drop-in upgrades.
Existing installations can install the pinned accelerator in the Qwen venv and
restart the service; the staged installation here has been upgraded.

The client negotiates `application/x-ndjson` on `/v1/audio/speech`. Each record
contains `sr` and base64 little-endian mono float32 PCM; `{"done":true}` terminates
a successful stream, and an `error` record fails it. Bounds, finite samples,
rate continuity and the terminal record are validated. WAV-only servers still
work, but cannot provide early playback. The worker produces roughly 0.67-second
codec chunks; the first decode can include extra context. Both typed Preview
and Speak consume chunks immediately. Local Preview keeps one audio sink open;
TX preserves sample-rate-converter history and avoids per-packet fades.
Stop aborts HTTP and drops queued audio. Mid-stream errors stop the over.

A 32 MiB memory-only LRU cache reuses completed phrases for identical text,
voice/profile, reference timestamp, instructions, speed and engine. It never
keys or plays automatically. A service restart clears it. Voice-library preview
samples retain their separate on-disk cache.

Measured on this RTX 4090/WSL installation (2026-09-23): stock warm Ryan took
10.1–13.1 seconds to return a complete similar phrase. Accelerated warm model
first chunks took 265–268 ms in a direct benchmark. Through HTTP, the prepared
phrase “Q R Z please? This is Kilo Zero Kilo Oscar Zulu.” returned first audio
in 433–576 ms and completed about 6 seconds of audio in 2.0–2.2 seconds; repeats returned
first audio in 1–2 ms from cache. These are server/client-network measurements,
not measured speaker or RF latency. Startup, model switches, GPU contention,
voice and text can change timings. No live radio TX was used.

Reproduce without audio output or radio access:

```bash
python3 tools/canary/benchmark_tts.py --voice qwen-ryan
```

## Native Windows alternative (not verified)

The handoff's alternative is an isolated Python environment on D: with CUDA
PyTorch, `qwen-tts`, Flask, soundfile and huggingface_hub installed. Do not modify
an existing system or vLLM environment. Set `HF_HOME` to a D: cache and set:

- `AETHER_TTS_SHARE` to the D: data directory;
- `AETHER_TTS_QWEN_PY` to that environment's `Scripts\python.exe`;
- optionally `AETHER_TTS_CB_PY` to a separate Chatterbox environment's interpreter.

Run `tts_server.py` manually in the Qwen environment. Windows package and CUDA
compatibility must be checked separately; the app's managed Start button currently
uses WSL. No native installer or Windows Python runtime is bundled.

## Settings and verification

The `SendAssist` AppSettings object owns `ServerUrl`, `VoiceId`, `VoiceName`,
`Style`, `SpeedPct`, `LevelDb`, `TailMs`, `PhoneticCallsigns`, `SpokenDigits`,
`SpellInitialisms`, `Niner`, `PanelHeight`, and `Macro1Name`/`Macro1Text` through
`Macro8Name`/`Macro8Text`. The standard PersistentDialog mechanism owns dialog
geometry. Existing radio and per-band settings retain their current owners.

Focused targets: `ham_speech_text_test`, `send_assist_gate_test`,
`tts_client_test`, `client_tx_speech_source_test`, `tx_voice_processor_test`, and
`send_assist_ui_test`. Run `tests/tts_server_test.py` with the staged runtime for
API tests using a temporary library and mocked synthesis, without radio access.

The runtime smoke checks cover `/health`, `/v1/voices`, Qwen preset/design/clone
speech and Chatterbox reference speech. Connected-radio checks remain pending:
USB/LSB TX-slice gating, MON, first-clip keying, tail/unkey, Stop and external MOX
off, and microphone cloning. Run the handoff section 4.5 checklist with the
operator present, a correctly rated dummy load, and minimum drive.

Send Assist is an operator-controlled voice keyer, not an unattended station.
For US Part 97 operation, the control operator remains responsible for station
identification and operation. See [station responsibilities](https://www.law.cornell.edu/cfr/text/47/97.103)
and [station identification](https://www.law.cornell.edu/cfr/text/47/97.119);
supervise every over.

## Single-RX SSB QSO trial

Open **QSO trial…** in Send Assist to review replies proposed from Copy Assist.
See [QSO trial](qso-assist-trial.md) for callsigns, real S-meter suggestions,
one-shot approval, and the optional bounded automatic clarification checkbox.
