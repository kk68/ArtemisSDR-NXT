# ANAN-7000DLE (openHPSDR Protocol 2) — documentation hub

Created 2026-09-11. Status: **implemented, tested, and functional — RX
(two windows, eight slices) and TX are working on the 7000DLE MkII;
`FEATURE_LEDGER.md` is the current implementation record.**

| Document | Purpose |
|---|---|
| [`IMPLEMENTATION_PLAN.md`](IMPLEMENTATION_PLAN.md) | Architecture, what is reused from HL2/SunSDR, phase order, safety gates, acceptance criteria |
| [`PROTOCOL_LEDGER.md`](PROTOCOL_LEDGER.md) | Byte-level Protocol 2 facts for the Orion MkII board with provenance and confidence |
| [`FEATURE_LEDGER.md`](FEATURE_LEDGER.md) | Implemented / partial / planned, with code and test ownership |
| [`PROVENANCE.md`](PROVENANCE.md) | Ported-file inventory: ArtemisSDR-NXT file, NereusSDR file, Thetis lines, and the porting rules |

## Current integration trial

**26.9.3.8:** two windows with four software slices each in the Orion MkII backend.
See [MULTI_RX.md](MULTI_RX.md) for controls, shared ADC0 limits and pending hardware
checks. The original phase descriptions below are historical bring-up context;
FEATURE_LEDGER is the current implementation record.

## Target

- Radio: ANAN-7000DLE MkII, Orion MkII board family. Thetis 2.10.3.15
  reports **FW v2.2.3 Protocol_2** (operator screenshot, 2026-09-11; an
  earlier recollection of a 2.1.26c `.rbf` file was stale). The TAPR build
  for this board is the "Orion MkIII" Quartus project revision, which in the
  shared source only changes the DAC clock domain (`Orion.v:1588`,
  `ORION_MKIII`). Board type `0x05`, protocol version 44 (spec v4.4), code
  version 22, beta 3. The ledger was read from the current
  `Orion2_P2_v2.2.10` source; rows marked **post-2.1** are 2.2-series
  additions whose exact 2.2.x sub-version is unknown, so they are
  "probably present, verify on the wire" for 2.2.3.
- Family string: `anan` (reserved; see the plan for the registration checklist).
- Product boundary for the first release: receive on one or two DDCs with the
  host WDSP chain, Alex filter/antenna/attenuator control, then transmit from
  the PC microphone through the DUC with LP-500-verified metering. PureSignal,
  the radio's own microphone, speaker audio to the radio, wideband and
  diversity are later phases.

## Authorized sources (Principle IV, clean-room)

All of these are public or open-source. None is decompiled.

1. `openHPSDR_Ethernet_Protocol_v4.4.pdf` (VK6PH) — the protocol specification.
   Mirror: `../../../_external_openhpsdr_zeus/docs/references/protocol-2/`.
2. TAPR OpenHPSDR-Firmware, Protocol 2 / Orion_MkII (GPL-3.0) — the gateware
   is the authority for what the radio *actually decodes*. Mirror:
   `../../../_external_openhpsdr_zeus/docs/references/firmware/orion-mkii_7000-8000dle/P2-gateware/Orion2_P2_v2.2.10/`.
3. **NereusSDR** (https://github.com/boydsoftprez/NereusSDR, GPL-3.0), a
   C++20/Qt6 port of Thetis with Protocol 1 and 2, PureSignal and WDSP, with
   per-line provenance back to Thetis, bench-fixed by ANAN-7000DLE MkII
   operators (its issue #257). **This is the primary port source**: the
   codec, Alex and decoder layers are ported from it with attribution as
   recorded in `PROVENANCE.md`. Scratch clone: `C:/tmp/NereusSDR`.
4. OpenHPSDR Zeus (GPL-2.0-or-later), a working P2 client verified on an
   Orion MkII; its `Zeus.Protocol2/Protocol2Client.cs` is the reference for
   bring-up order, pacing and firmware quirks. Mirror: `../../../_external_openhpsdr_zeus/`.
5. piHPSDR and Thetis (GPL), secondary open-source references. Thetis is
   the ultimate source of most ported logic; its line numbers are cited.
6. Behaviour observed on the wire from **our own** radio. Unlike the SunSDR
   work, the openHPSDR protocol is public, so observing our radio's traffic
   is a clean input under Principle IV.

ArtemisSDR-NXT is GPLv3; every source above is GPL-compatible. Cite the source and
line for every wire fact in the protocol ledger, as `docs/sunsdr/` does.

## Rules that carry over from the SunSDR fork rules

- Protocol/transport code lives under `src/core/backends/anan/`.
- Update `FEATURE_LEDGER.md` and, for TX facts, `PROTOCOL_LEDGER.md` in the
  same commit as the change.
- TX was developed structurally offline through T0–T3 and is now implemented,
  tested, and functional on the physical backend (`canTransmit = true`);
  simulation/fake-radio transports remain network-incapable and can never
  reach a radio.
- Every TX intent (UI MOX, TUNE, CAT, TCI, hardware PTT, CW) goes through one
  serialized TX session controller. Active MOX/TUNE never persists.
- Preserve the existing RX/CPAN/audio/panafall/persistence behaviour of the
  other families; the seam is shared.
