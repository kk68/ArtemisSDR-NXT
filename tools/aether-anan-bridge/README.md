# aether-anan-bridge

Radio-side UDP relay for an openHPSDR Protocol 2 radio (ANAN) over a routed
link, the Protocol 2 counterpart of `Artemis.SunSDR.Bridge`. Run it on a
machine that sits on the radio's LAN and is reachable from the Aether
computer over a VPN (WireGuard). Nothing else from Aether runs on that
machine: one C++20 file, no dependencies, one static-ish binary.

```bash
g++ -O2 -std=c++20 -o aether-anan-bridge main.cpp
./aether-anan-bridge --radio <anan-ip> --listen 10.8.0.10
```

Then in Aether: **Connect to Radio → Connect by IP**, radio type **ANAN
(openHPSDR Protocol 2)**, address the bridge machine's VPN address.

## What it does

| direction | how |
|---|---|
| client → radio | packets arriving on the bridge's ports 1024..1029 go to the radio's same port, from one radio-facing socket |
| radio → client | every radio reply comes back to that socket tagged with the radio's source port (1025 status, 1026 mic, 1027+ wideband, 1035+ DDC IQ); the bridge forwards it to the client **from the bridge socket bound to that same port**, because Aether's client tells the streams apart by the radio's source port |
| discovery | Aether's unicast probe to the bridge's port 1024 is relayed; the reply carries the radio's MAC and board, and Aether uses the bridge as the address |
| set-IP (port 1024, byte 4 = 3) | rebroadcast on the radio's LAN (`--broadcast`), because the gateware honours it only as a broadcast |
| clients | one at a time, the most recent sender wins, as the Artemis bridge does; the radio's own busy guard and single stream owner make more meaningless |

Every ANAN feature crosses unchanged, because all of them live in Aether:
PureSignal (the synced feedback pair), diversity (the second ADC pair),
calibrated drive, TUNE/MOX/2TONE, meters, per-radio memories keyed by MAC.

## Bandwidth (the only real limit)

| stream | 384 kHz | 48 kHz low bandwidth mode |
|---|---|---|
| receive | 18.4 Mbit/s down | 2.3 Mbit/s (Aether: "Use low bandwidth mode" on the Connect page, fixed 48 kHz) |
| PureSignal pair while keyed | 18.4 down (fixed 192 kHz) | 18.4 |
| transmit while keyed | 9.2 up (fixed 192 kHz DUC) | 9.2 |

Phase 2 of the bridge (session keeper on the LAN, DUC pacing from a jitter
buffer, resampling of the DUC and the PureSignal pair) trims the fixed
192 kHz streams; phase 1 relays them as they are.

## Options

- `--radio <ip>`: the ANAN's LAN address (required).
- `--listen <ip>`: the address the remote client talks to. Default every
  interface. On a machine that also hears other controllers' LAN broadcasts,
  give the VPN or LAN address: a socket bound to a unicast address never
  receives broadcasts, so the bridge cannot be hijacked by a LAN discovery.
- `--broadcast <ip>`: LAN broadcast for the set-IP relay (default
  255.255.255.255).
- `-v`: verbose.

Stats every 10 s on stdout: throughput each way, dropped sends, discovery
and set-IP counts.

## Security

None of its own. Protocol 2 has no authentication; expose the bridge only
through a trusted VPN, never on the public internet.
