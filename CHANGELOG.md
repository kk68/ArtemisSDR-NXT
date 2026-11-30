# Changelog

All notable changes to ArtemisSDR-NXT are documented in this file.
Format follows [Keep a Changelog](https://keepachangelog.com/).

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
