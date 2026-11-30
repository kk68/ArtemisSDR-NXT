# Security Policy

## Reporting a vulnerability

If you find a security problem in ArtemisSDR-NXT, please report it
**privately** instead of opening a public issue: use GitHub's private
vulnerability reporting on this repository
(https://github.com/kk68/ArtemisSDR-NXT/security/advisories/new), or contact
the maintainer (K0KOZ) through GitHub.

Please include a description, steps to reproduce, and the possible impact.
Reports are acknowledged as soon as practical, and fixed before any public
disclosure.

## Scope

ArtemisSDR-NXT talks to radios and other programs over the local network and
the internet. Relevant areas include:

- Parsing of radio data streams (SunSDR2, openHPSDR Protocol 1/2, VITA-49)
- Malformed status or control messages from a radio or remote bridge
- Crafted UDP/TCP packets (denial of service)
- Credentials in logs or settings exports (passwords belong in the OS keychain)
- Network servers the app can run: TCI, CAT/rigctld, the automation bridge
- The VST plug-in host and its helper processes

## Known design limitations

- CAT (rigctld / Kenwood), TCI and the KISS TNC are off by default. When the
  operator enables them they listen on all network interfaces without
  authentication, as these protocols do in other radio software. Anyone on the
  same network can then control and key the radio. Operators should enable them
  only on trusted networks; firewalling is the intended control.
- The automation bridge is a local named pipe restricted to the current user.

## Supported versions

Only the latest release and the `main` branch receive security fixes.
