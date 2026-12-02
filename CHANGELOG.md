# Changelog

All notable changes to ArtemisSDR-NXT are documented in this file.
Format follows [Keep a Changelog](https://keepachangelog.com/).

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
