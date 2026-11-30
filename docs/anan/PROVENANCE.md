# ANAN backend provenance — ported-file inventory

Every file under `src/core/backends/anan/` that is derived from an upstream
project is listed here with its chain of sources. Per-file licence headers
live in the sources themselves; this table is the grep-able summary, in the
shape NereusSDR's `docs/attribution/THETIS-PROVENANCE.md` uses.

ArtemisSDR-NXT is GPLv3. NereusSDR is GPLv3; Thetis and its ChannelMaster are
GPL-2.0-or-later / LGPL-2.0-or-later; the TAPR gateware is GPL-3.0. All
compatible. Richard Samphire's (MW0LGE) dual-licensing statement applies only
to his own Thetis contributions and is reproduced verbatim in every ported
file whose Thetis source carries it.

## Porting rules (from NereusSDR `docs/attribution/HOW-TO-PORT.md`)

1. Copy the upstream file's entire licence header verbatim into the port.
2. Prepend an ArtemisSDR-NXT citation block naming the sources and a
   modification history with date, human author and AI tooling.
3. Preserve every inline attribution marker (`//-W2PA`, `//MW0LGE [x.y.z]`,
   `//N1GP`, `//DH1KLM` ...) at the corresponding position.
4. Every `From Thetis <file>:<lines> [<version>]` citation keeps its version
   stamp so upstream drift stays visible.

## Files

| ArtemisSDR-NXT file | NereusSDR source | Thetis / other source | Type | Notes |
| --- | --- | --- | --- | --- |
| `src/core/backends/anan/AnanProtocol.h` | `src/core/codec/IP2Codec.h`, `codec/CodecContext.h`, `DdcAssignment.h` | NereusSDR-original interface; field defaults cite Thetis `netInterface.c:1416` create_rnet | port (reduced) | `CommandState` is `CodecContext` reduced to Orion MkII fields; renames noted inline |
| `src/core/backends/anan/AnanProtocol.cpp` (composers, Alex builders) | `src/core/codec/P2CodecOrionMkII.cpp` | `ChannelMaster/network.c:821-1248`, `network.h:263-358`, `netInterface.c:461-485, 605-726` [v2.10.3.13..15] | port | Includes the #257 MkII relay split and the 2026-05-23 Alex1 bench fixes |
| `AnanProtocol.cpp` (`alex::` filter map) | `src/core/codec/AlexFilterMap.cpp` | `Console/console.cs:6830-6942, 6953-7067, 7168-7234, 15487-15510` [v2.10.3.15] | port | `computeRxPreselector` dropped: this board always uses the BPF1 bank |
| `AnanProtocol.cpp` (`assignDdcs`) | `P2CodecOrionMkII::applyDdcAssignment` | `Console/console.cs:8199-8303` [v2.10.3.15] | port | G2-class branch only; PureSignal/diversity pair on DDC0/1 |
| `AnanProtocol.cpp` (decoders / DUC frame) | `src/core/P2RadioConnection.cpp` processIqPacket, processHighPriorityStatus, decodeMicFrame132, txIqFrameForTest | `ChannelMaster/network.c:509-806` [v2.10.3.13]; `deskhpsdr/src/new_protocol.c:2795-2816` [@120188f] | port | |
| `src/core/backends/anan/AnanClient.{h,cpp}` | `src/core/P2RadioConnection.{h,cpp}` (init, connectToRadio, disconnect, onReadyRead, onKeepAliveTick, heartbeat, setReceiverFrequency, setTxFrequency, setMox, setAntennaRouting) | `ChannelMaster/network.c:362-376, 509-637, 1417-1440`, `netInterface.c:83, 163-203`, `Console/console.cs:6827-7234, 15464-15510` [v2.10.3.13..15]; NereusSDR bench findings 2026-04-27, 2026-05-22, 2026-07-27, PR #306 | port (reduced) | Receive-first: no DUC stream, no TX ring, no PureSignal pump yet; DSP and models stay above this class |
| `src/core/backends/anan/AnanDiscovery.{h,cpp}` | none (mirrors ArtemisSDR-NXT `sunsdr::SunSdrDiscovery`) | wire facts from TAPR `Ethernet/sdr_receive.v:80-107`, `Ethernet/sdr_send.v:177-181` via `AnanProtocol` | ArtemisSDR-NXT-original | |
| `tests/anan_client_test.cpp` | none | | ArtemisSDR-NXT-original | fake radio on 127.0.0.1 |
| `src/core/backends/anan/AnanBackend.{h,cpp}` | none (composition over the ported client/codec, shaped like ArtemisSDR-NXT `sunsdr::SunSdrBackend`) | S-meter offset 4.841644 from Thetis `clsHardwareSpecific.cs:408-423` [v2.10.3.15] via NereusSDR `HpsdrModel.h`; attenuation added per `console.cs:46824`; antenna routing per `netInterface.c:479-481` via NereusSDR `AlexController` | ArtemisSDR-NXT-original | receive-only, one slice on DDC2 |
| `tests/anan_backend_test.cpp` | none | | ArtemisSDR-NXT-original | fake radio on 127.0.0.1 |
| `tests/anan_protocol_test.cpp` | `tests/tst_p2_codec_orionmkii.cpp`, `tests/tst_alex_filter_map.cpp` | expected values cite the same Thetis lines | port (fixture) | Rewritten from QTest to the project's `check()` style |

Gateware cross-checks (`High_Priority_CC.v`, `General_CC.v`,
`Rx_specific_C&C.v`, `Tx_specific_C&C.v`, `Ethernet/sdr_send.v`,
`Ethernet/sdr_receive.v`, `Orion.v`) are cited in `PROTOCOL_LEDGER.md`; they
confirm byte positions and were not transcribed.
