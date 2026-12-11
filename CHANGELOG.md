# Changelog

All notable changes to ArtemisSDR-NXT are documented in this file.
Format follows [Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

## [1.0.6] — 2026-12-11

### Added
- **DMR, System Fusion and D-STAR receive on the SunSDR2 DX**, decoded in the
  app from slice A's IQ. DMR Tier II: talker and talkgroup IDs, time slot,
  colour code, call log. Fusion: callsigns, repeaters, DG-ID. D-STAR: header
  and message. Receive only.
- **Voice through a user-installed codec plugin** (`sdk/dvcodec`, MIT). No
  codec is included or shipped. While DMR or Fusion receive runs, slice A
  plays decoded speech or silence, never the raw digital audio. Encrypted DMR
  calls are flagged and their voice is never passed to the codec.
- **Signal ID tab**: names each transmission on slice A with the evidence:
  FM with CTCSS, APRS/AX.25 (decoded), DMR, Fusion, P25 phase 1 (NAC and data
  units), 9600-baud packet, and others.

### Fixed
- **Out-of-band (GEN) frequencies on the SunSDR** are restored at start-up up
  to 184.32 MHz; anything above 148 MHz used to fall back to a band default.

## [1.0.5] — 2026-12-11

### Fixed
- **APRS / AX.25 transmit on the SunSDR2 DX.** The host TX chain holds
  200-300 ms of audio and the modem stopped feeding at the last flag, so the
  closing flags and checksum never went out and no packet was decoded. Every
  AX.25 transmission now ends with 1 s of silence to flush the chain. Verified
  on air on 144.390: beacons and messages reach APRS-IS.
- **APRS replies from IGates** (third-party `}` traffic) are unwrapped, so
  acks and replies from WXBOT, SMSGTE and other internet services are
  recognised. Messages whose addressee is not padded to 9 characters are
  accepted.
- **Repeated APRS messages.** A reply from the station you messaged, or an
  IGate echoing your own message back, now counts as delivery and stops the
  retries. Retries back off (30 s, then 60 s; 3 sends at most), and turning
  the modem off cancels them instead of a retry switching the modem back on.
- **Start-up freeze on the SunSDR** when a VST plug-in loaded while the radio
  connected: the GUI thread no longer waits for the TX or idle-traffic
  threads to exit.

### Added
- **FM repeater operation on the SunSDR**: offset direction and offset
  (standard split filled in per band), CTCSS tone, remembered per receive
  frequency; the VFO shows the TX frequency while keyed in FM.

## [1.0.4] — 2026-12-09

### Added
- **Tools menu**, ported from upstream AetherSDR v26.9.3 (#5595), which the
  26.9.3 backport had left out. It sits between Profiles and View and holds
  Add Panadapter, Artemis Audio, CW Keyer, Copy Assist, ArtemisModem,
  Configure KiwiSDR (opens Radio Setup → Antennas), Start SWR Scan, Pre-tune
  ATU Bands, Clear ATU Memories, Callsign Lookup, PSK Reporter, FreeDV
  Reporter, Net Scheduler, Memory, Waveforms, Radio Health, GPS Dashboard and
  Network. Entries move there rather than appearing twice: Waveforms from
  File; Network, Memory and Net Scheduler from Settings; Callsign Lookup, PSK
  Reporter, FreeDV Reporter and ArtemisModem from View; Radio Health from
  Help. The ATU entries are hidden on radios without a tuner (SunSDR2 DX,
  ANAN); Waveforms, GPS Dashboard and CW Keyer follow their existing
  capability gates. Upstream's Runtime Monitor is not included.

### Changed
- **Remaining "Aether" text on screen now reads Artemis / ArtemisSDR-NXT**:
  the Tools entry for the channel strip (Artemis Audio), power-calibration
  prompts, the transverter warning, the ASIO ring-capacity row, settings and
  calibration import errors, and the default names of exported memories,
  MIDI profiles, KiwiSDR receiver lists and shortcuts. Upstream attribution
  and internal identifiers (settings keys, credentials, file formats, the
  program name given to a Flex radio) are unchanged, so settings carry over.

## [1.0.3] — 2026-12-07

### Added
- **SunSDR2 DX frequency calibration.** The Calibration page's Frequency
  Calibration (crystal error in ppb, stored per radio) now applies to the
  SunSDR as on the ANAN and HL2, to RX1, RX2 and the TX carrier; a change
  re-tunes at once. On the bench SunSDR, -1468 ppb brought RADE's offset on a
  20 m station from +30.5 Hz to +11 Hz, in line with the calibrated ANAN.
- **CAT on a COM port.** Each CAT port can also serve a serial port in its
  dialect (Windows: one end of a com0com / VSPE virtual pair) for COM-only
  programs such as Winlink Express and N1MM. New Serial column in the CAT
  table; 115200 8N1 by default. Not yet run end to end with Winlink.
- **Kenwood DA** (TS-590S/890S/990S): DA1 turns USB/LSB into DIGU/DIGL, DA0
  back, as Winlink's TS-590S driver sends for USB Digital.
- **FreeDV / RADE page in Network Diagnostics.** The figures of FreeDV's Stats
  window, measured by this app's own RADE decoder and encoder, so they read the
  same on every radio (SunSDR, ANAN, HL2, Flex). The page appears once RADE
  has run.
  - Modem state, SNR (3 kHz), frequency offset, and the **clock offset** in
    ppm between this receiver and the transmitting station, from the drift of
    the decoder's frame timing (timing slips undone; needs about 10 s of
    sync).
  - Per over: length and SNR min / average / max. Per session: time in sync,
    syncs, overs lost vs closed by an end-of-over frame.
  - Decoder and encoder cost per 120 ms frame, receive audio peak and clipped
    samples, transmit modem RMS/peak level, FreeDV Reporter connection.
  - SNR and frequency-offset charts (while synced) and a **heard stations**
    list from decoded end-of-over callsigns, with SNR and offset.
  - **Bit errors**: every 120 ms frame carries a 3-bit unique word; its
    errors are RADE's counterpart of FreeDV's Bits / Errs (last second, per
    over, session, and a chart). Sync losses are split into "dropped on
    errors" (more than 7 in a second) and "faded" (no pilots for 3 s).
  - SNR to 0.1 dB from the decoder's own estimate (the API rounds to whole
    dB), and chart axes on round values.

### Fixed
- **SunSDR2 DX lost 0.23% of its receive samples.** A state-repeat command
  sent every 2 s as a heartbeat made the radio send 1557-1560 IQ packets/s
  instead of 1562.5, with no sequence gap to show it: a hole in about a third
  of RADE's 120 ms frames. ExpertSDR sends no such heartbeat. It now goes out
  only if telemetry stops for 3 s; verified at 1562.52/s live.
- **RADE receive filter cut its lowest carrier.** The slice filter was
  750-2250 Hz with RADE's carriers at 750-2200 Hz; now 600-2400 Hz.
- **ANAN receive blast after unkey.** The first ~100 ms of receive audio
  after unkey came out about 11 dB over full scale (clipping Data2G, WSJT-X
  and the speaker). Receive audio now stays silent until 250 ms after the
  transmit drain. Not yet re-measured on air.
- **Ragtime could not read the dial over the rigctld CAT port.** A '+'
  (extended response) prefix stayed on for the rest of the connection
  instead of covering only its own command, as in Hamlib's rigctld. Ragtime
  probes a meter with "+l" and then reads the frequency with a plain "f",
  accepting only a bare number, so it never saw the dial ("rigctld didn't
  tell the frequency in 10 s"). '+' now applies to its own line only.
  Picking a frequency in Ragtime also failed: it tunes with
  "F currVFO <hz>", and currVFO (Hamlib's name for the current VFO) was not
  a recognized VFO name, so every set command naming it answered RPRT -1.
- **UI froze for up to a minute when RADE was switched on soon after
  startup.** Activation created a new worker thread and waited for it to
  start the engine, but Windows cannot run a new thread while a DLL is being
  loaded, and a VST3 plug-in (Clear.vst3) sometimes takes 47–59 s to load at
  startup instead of 4 s. The engine now starts on the UI thread (1–2 ms)
  before moving to a single RADE worker that lives for the whole session, and
  switching RADE off no longer waits on that worker.
- **RADE heard-station SNR read low.** The heard list took the SNR at the
  end-of-over frame, where RADE's running average is at its lowest, so it
  read well below the station's typical SNR (2.3 dB against 4–5 dB live). It now lists the over's
  average (tooltip: lowest and highest). The VFO SNR and the SNR sent to
  FreeDV Reporter are rounded instead of truncated, which read up to 1 dB low.
- **ANAN stream hijacked by LAN scanners.** Protocol 2 streams to whichever
  host last sent the radio a command, so a network scanner probing port 1024
  (Ubiquiti WiFiman here) diverted the IQ, mic and status streams until the
  next 500 ms keepalive: 60–470 ms holes about twice a minute, found by wire
  capture. The client now sends a General as soon as the stream has been
  silent for 25 ms (retrying every 100 ms for up to a second), so a probe
  costs a few tens of milliseconds instead of up to half a second.
- **Display throttled to 4 fps on SunSDR and ANAN.** The adaptive throttle
  cut the panadapter frame rate after any packet loss. These radios stream
  raw IQ at a fixed rate and the spectrum is drawn on this PC, so a lower
  frame rate sent nothing less over the network and only made the display
  stutter for half a minute. It no longer engages on them.

## [1.0.2] — 2026-12-03

### Added
- **NNR in the VFO DSP tab.** On radios with host noise reduction (SunSDR2 DX,
  ANAN) the neural noise reducer's toggle and level sit on their own row above
  ADSP, in sync with the ADSP control. Verified live on both radios.
- **Network Diagnostics for SunSDR2 DX and ANAN.** These read "Off" with flat
  charts before. Now:
  - Link quality, packet loss and arrival gap/jitter from the radio's own
    streams, listed by name (RX1/RX2 IQ and Telemetry on SunSDR; each DDC,
    Status and Mic on ANAN).
  - **Latency** by ICMP echo (what `ping` measures), once a second, timed to
    the microsecond, since neither radio's own protocol answers anything that
    could be timed. Both bench radios answer in well under 1 ms. A radio or
    network that blocks ping shows "not measured".
  - Audio Playback and Audio Health describe local demodulation: fed rate,
    PortAudio output ring and real starvations, with an RX speaker row and a
    TX audio row, and RX vs TX (keyed) rate charts.
  - A **Transmit** panel: TX packet rate against nominal (SunSDR 195.3/s,
    ANAN 800/s), packets sent as silence because TX audio ran dry, late
    schedule restarts, worst send lateness and send failures.

### Fixed
- Audio Playback showed about 1000 "underruns" a second on SunSDR and ANAN.
  That counter counted the 1 ms fallback timer finding an already-drained
  buffer, not dropouts; real output-ring starvations are shown instead.
- SunSDR: a MOX could drive the network rating to Poor and engage the
  frame-rate throttle, by scoring the TX handover pause as jitter and the
  sequence jump at unkey as tens of thousands of lost packets. Verified fixed
  live.

## [1.0.1] — 2026-12-01

### Added
- **Stream In** (virtual audio cable → TX audio) next to Stream Out, each with
  its own device, sample rate, buffer and ring size, and the routing spelled
  out in Radio Setup. Speaker mute does not mute either stream. Verified on
  air with VarAC, file transfer and Winlink (VARA) on the ANAN-7000DLE and
  SunSDR2 DX.
- **Built-in FreeDV RADE V1** on radios that take TX audio from the host
  (SunSDR2 DX, ANAN, Hermes-Lite 2, Icom), previously Flex only. Receive is
  verified on air on SunSDR2 DX and ANAN-7000DLE; transmit is clean in the
  logs and awaiting an on-air decode report. RADE uses the band's sideband
  (DIGL on 160/80/40 m, DIGU on 60 m, 30 m and up) and follows band changes.
- FreeDV Reporter: double-click a station to tune to it (and start RADE for a
  RADE station).
- **TX ARMED** title-bar badge while any automatic transmitter is
  armed; click to disarm.

### Fixed
- Output power could follow a stale drive level (e.g. 170 W with the slider at
  87 W) until the RF power slider was moved. The calibrated drive is now sent
  on every key path (MOX, PTT and CW), on every radio with host drive
  calibration.
- NR4, DFNR and BNR downloads went into a different folder from the one the
  app loaded them from, so they asked to be downloaded again after a restart.
  Existing downloads are moved to the right place on first start.
- Turning BNR on (or restoring it at start-up) loaded the NVIDIA model on the
  audio thread and stopped all receive audio for up to a minute. The model
  now loads in the background.
- RADE: slice mute, mode and filter are restored when RADE is switched off,
  on app close, and on the next start after a crash.

## [1.0.0] — 2026-11-30

First release under the ArtemisSDR-NXT name (formerly the AetherSunSDR build,
last version 26.9.3.33).

### Added
- Native SunSDR2 DX and ANAN-7000DLE (openHPSDR Protocol 2) receive and
  transmit, carried over from AetherSunSDR, together with Hermes-Lite 2 and
  FlexRadio support inherited from AetherSDR.
- SunSDR2 DX dual receive: RX1 and RX2, each with its own panadapter, up to
  4 slices (2 per receiver).
- One-time import of AetherSunSDR settings on first launch (settings database
  and backups, VST rack state, themes, MIDI). Downloads, caches and logs are
  not copied; the old settings are left untouched.

### Changed
- New name, icons and installer. Installs as `ArtemisSDR-NXT.exe` with its own
  installer ID, side by side with any AetherSDR install.
- Settings, logs and recordings live in `ArtemisSDR-NXT` folders.
- Update checks, bug reports and "What's New" use
  https://github.com/kk68/ArtemisSDR-NXT.
- The default panadapter background is a plain dark fill.

### Notes
- ArtemisSDR-NXT is a modified version of AetherSDR (GPL v3). The AetherSDR
  changelog up to 26.9.3.33 is kept in
  [docs/history/AETHERSDR-CHANGELOG.md](docs/history/AETHERSDR-CHANGELOG.md).
