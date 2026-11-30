# Contributing to ArtemisSDR-NXT

Thanks for your interest in ArtemisSDR-NXT, an SDR client for the SunSDR2 DX,
ANAN (openHPSDR Protocol 2), Hermes-Lite 2 and FlexRadio transceivers,
maintained by K0KOZ.

## Reporting bugs

- Use **Help → File an Issue** in the app, or open an issue with the bug-report
  form at https://github.com/kk68/ArtemisSDR-NXT/issues.
- Include the ArtemisSDR-NXT version (Help → About), radio model and firmware,
  Windows version, steps to reproduce, and the log file from that session.
- Check existing issues first.

## Suggesting features

Open an issue with the feature-request form. Describe the problem you want
solved and how you operate, not only the solution. One feature per issue.

## Submitting code

1. Open or pick an issue, and for anything large agree the approach first.
2. Fork the repository and create a branch from `main`.
3. Follow [AGENTS.md](AGENTS.md) (build, conventions, radio-safety rules) and
   [CONSTITUTION.md](CONSTITUTION.md). End each commit subject with the
   principle it honours, e.g. `Principle XI.`
4. Build and test with the repository scripts:
   `.\rebuild-and-launch.ps1 -NoLaunch` and the focused test targets.
5. Sign every commit and open a pull request referencing the issue
   (`Fixes #N`).

Radio-safety rules are not negotiable: all transmit requests go through the one
TX session controller, MOX/TUNE state is never persisted, and tests must be
unable to key a real radio.

## Licence

By contributing you agree your contribution is licensed under the GPL v3
([LICENSE](LICENSE)), the licence of ArtemisSDR-NXT and of the AetherSDR code it
is based on.
