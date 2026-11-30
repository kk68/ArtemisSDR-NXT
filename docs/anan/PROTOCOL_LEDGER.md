# ANAN-7000DLE Protocol 2 ledger (Orion MkII, gateware 2.2.x; radio runs 2.2.3)

Every row names its source. Confidence: **RTL** = read in the gateware
Verilog (authoritative for what the radio decodes); **Spec** = protocol PDF
v4.4; **Zeus** = behaviour of the working GPL client on the same board;
**Nereus/Thetis** = the ported code path, with the Thetis line it cites;
**Wire** = observed on our radio (none yet). Paths are relative to
`_external_openhpsdr_zeus/docs/references/` unless stated.

Facts the ported codec (`AnanProtocol.cpp`) implements beyond the rows below:

| Fact | Detail | Source / confidence |
|---|---|---|
| Alex register word split | Alex0 (bytes 1432-1435) = RX antenna bits 24-26, RX-only mux bits 8-11 (EXT2=10, EXT1=9, XVTR=8, bypass-out=11 or master-in=14 on MkII), T/R bit 27 + trx_status 18 while keyed, LPF bits 20-23/29-31, HPF/BPF bits 1-6/12/3. Alex1 (1428-1431) = TX antenna 24-26, trx_status 18 + rx2_gnd 8 while keyed, TX LPF, ADC1 HPF (bypass never mirrored) | Nereus/Thetis `network.h:263-358`, `netInterface.c:461-485, 605-726`; G2E bench fix 2026-05-23 |
| MkII relay split | if mkiibpf and (rx_only_ant == 1 or tx) then RL17 (bit 11) = rx_out, else RL22 (bit 14) = rx_out. EXT1 selection on the MkII board must drive bit 14, not bit 11 | Nereus/Thetis `netInterface.c:461-477` [v2.10.3.13], NereusSDR issue #257 (7000DLE MkII operators) |
| Bring-up order (Thetis) | `SendStart`: run=1 then General, Rx-specific, Tx-specific, High-priority back to back; keepalive General every 500 ms plus High-priority every 100 ms; watchdog byte 38 = 1 | Nereus/Thetis `network.c:362-369`, `netInterface.c:83`, `network.c:1417-1440` (Zeus inserts 50 ms gaps; both work on this board) |
| Primary RX DDC | 2-ADC boards put RX1 on DDC2 (DDC0/1 reserved), RX2 on DDC3 | Nereus/Thetis `console.cs:8216-8303` [v2.10.3.15] |
| ADC selection per DDC | `rx_adc_ctrl1` bits 2n+1:2n select ADC0/1/2 for DDC n<4, `ctrl2` for DDC4-7; EXT1/EXT2 antennas route their slice to ADC1 (NereusSDR policy); PureSignal sets DDC1 to ADC2 via `(ctrl1 & 0xf3) or 0x08` | Nereus/Thetis `setup.cs:16935-16944`, `console.cs:8273` |
| Port-1024 hazard (bench-found 2026-09-11) | `General_CC.v:107` validates ONLY byte 4 == 0 before latching bytes 5-59, so a Hermes-Lite Protocol 1 discovery datagram (`EF FE 02` + zeros, byte 4 = 0) broadcast to 1024 is taken as a general command: watchdog off, PA off, `Alex_enable = 0` (relays drop, RF gone) until the next real general packet. Aether's HL2 sweep (every 5 s) produced a ~1 s receive dropout every 5 s on the 7000DLE; the sweep is paused for the life of an ANAN session (`MainWindow_Session.cpp`). Any other host running P1 discovery on the LAN can do the same to a streaming P2 radio. | RTL `General_CC.v:100-151`; Wire (heard on the bench) |
| Discovery-while-streaming cost (bench-found 2026-09-11) | On FW 2.2.3 the radio answers a discovery request while running, and each answer stalls the DDC stream: the bench log shows a DDC2 sequence gap of ~209 packets (~260 ms) every 3.000 s, the period of Aether's ANAN sweep, with the radio's own sequence counter jumping (packets never sent, not dropped by the host). Aether now stops its ANAN sweep for the life of an ANAN session and backs the sweep off to 30 s while any discovered radio reports in-use, so a Thetis session on the same LAN is not disturbed either. | Wire (log `aether.anan` sequence gaps); `Release_notes_2.2.10.txt` 2026 Jan 31 for the reply-while-running feature |
| DUC stream on receive | NereusSDR sends silent 240-sample DUC frames at 800/s even while receiving ("the radio expects continuous TX data on port 1029 even in RX-only mode", uncited); Thetis streams outbound continuously too; Zeus sends only while keyed and receives fine on an Orion MkII. `AnanClient` sends none until A4. **Verify on the wire in A2**: if receive stalls or the status packet reports otherwise, add the silent stream. | Nereus `P2RadioConnection.cpp` init (uncited claim); Zeus `Protocol2Client.cs` TxIqSenderLoop; unconfirmed |
| DUC stream lifecycle (ArtemisSDR-NXT decision, 2026-09-14) | No DUC packets on receive. The pacer starts with silence once the session is Armed (after DUC frequency, drive and PA enable, before PTT), so the DUC FIFO holds a cushion when the key goes down; modulation or the tune carrier is admitted after PTT; on unkey the stream goes silent first, then PTT off, PA off, then the pacer stops. Zeus's keyed-only behaviour, extended by the pre-key cushion NereusSDR primes on MOX. | `AnanTxSessionController.cpp`, `AnanBackend_Tx.cpp`; to be confirmed on the wire in T4 |
| Mic and DUC scaling | Mic int16/32768; DUC float times 8388607 clamped, never times 2^23 | Nereus `decodeMicFrame132`, `txIqFrameForTest`; deskhpsdr `new_protocol.c:2795-2816` |

| Fact | Detail | Source / confidence |
|---|---|---|
| Discovery request | UDP to port 1024, 60 zero bytes with `[4]=0x02`; broadcast per interface plus unicast | `sdr_receive.v:80-107` RTL; `Zeus.Protocol2/Discovery/RadioDiscoveryService.cs:57-61` |
| Discovery reply | 60 B: `[4]` status 0x02 idle / **0x03 already running**, `[5..10]` MAC, `[11]` board type (**0x05 = Orion MkII**), `[12]` protocol 44, `[13]` code version (22 → 2.2), `[20]` DDC count, `[23]` beta (10 → 2.2.10) | `Ethernet/sdr_send.v:177-181`, `Orion.v:831-834` RTL |
| Set IP (radio address) | 60 B **broadcast** to port 1024: `[4]=0x03`, `[5..10]` target MAC (other MACs ignore it), `[11..14]` IPv4 BE; written to EEPROM, then the FPGA resets; no reply. `0.0.0.0` / `FF.FF.FF.FF` = no static address (DHCP, then APIPA). Unicast is ignored (`3: if (broadcast)`). Aether: `setIpRequest`, `AnanDiscovery::broadcastSetIp`, verb `anan.setRadioIp`, Radio Setup → Receive → Radio Network Address | `sdr_receive.v` ST_SETIP (Anvelina PRO III / Odyssey 2 gateware, same module as Orion MkII), `network.v static_ip_assigned` |
| Busy guard | Refuse to connect on 0x03; two controllers make every Alex relay chatter. **post-2.1:** replying to discovery while running was added 2026-01-31, so a 2.1.26 radio that is already owned answers with **silence**, not 0x03 — treat no reply from a known address as "possibly busy" | Zeus `docs/lessons/p2-second-master-relay-chatter.md`; `Release_notes_2.2.10.txt` 2026 Jan 31 |
| Port map | Host→radio: 1024 general, 1025 DDC-specific, 1026 DUC-specific, 1027 high-priority, 1028 speaker audio, 1029 DUC IQ. Radio→host: 1025 high-priority status, 1026 mic, 1027+n wideband, **1035+n DDC n IQ**. Overridable in general packet bytes 5–22 — **post-2.1:** honouring non-default ports was added 2026-01-31; on 2.1.26 always use the defaults | `General_CC.v:104-126` RTL; release notes 2026 Jan 31 |
| Demux | Radio→host streams are told apart by **source port** | Zeus `Protocol2Client.cs:572-621` |
| General packet | 60 B to 1024. `[0..3]` seq, `[4]=0`, ports, `[37]` bit0 timestamp/VITA (bit3 not decoded), **`[38]` bit0 arms the watchdog**, **`[58]` bit0 PA enable**, `[59]` Alex enable bitmask (bit0 must be set or the Alex SPI is dead) | `General_CC.v:107-151`, `Orion.v:2305` RTL |
| Start/stop | Not in the general packet: **high-priority `[4]` bit0 = run** | `High_Priority_CC.v:174-181` RTL |
| Bring-up order | General → 50 ms → DDC-specific → 50 ms → DUC-specific → 50 ms → high-priority(run=1). Skipping DUC-specific leaves the MkII BPF latched to a random band | Zeus `Protocol2Client.cs:646-657` |
| Sequence numbers | **Independent counter per destination port**; a shared counter makes the first high-priority packet arrive at seq ≥ 2 and the stream is silently dropped | Zeus `Protocol2Client.cs:375-384`; `High_Priority_CC.v:160-181` |
| Watchdog | If armed, ~2 s without any C&C packet clears `run` and PTT | `Orion.v:855-871`, `High_Priority_CC.v:148-152` RTL |
| Keepalive | High-priority every 100 ms; other C&C re-sent round-robin | Zeus `Protocol2Client.cs:2601-2631` |
| High-priority packet | 1444 B to 1027. `[4]` bit0 run, bit1 PTT0; `[5]` bit0 CWX, bit1 dot, bit2 dash; `[9+4n]` DDC n **phase word** BE; `[329..332]` DUC phase word; `[345]` drive 0–255; `[1400]` DLE outputs (bit0 XVTR, bit1 AF mute inverted, bit2 auto-tune); `[1401]` open collector, USEROUT0..6 in bits 1..7; `[1428..1429]` Alex TX word (ANT1-3, used only while PTT and only if exactly one antenna bit set — **post-2.1?** added 2024-01-07; on 2.1.26 the TX antenna must already be in the RX0 word's antenna bits before PTT, so always set both); `[1430..1431]` Alex RX1 word; `[1432..1433]` Alex TX filter word; `[1434..1435]` Alex RX0 word; `[1442]` ADC1 attenuator 0–31 dB; `[1443]` ADC0 attenuator | `High_Priority_CC.v:132-224`, `Orion.v:785-791, 2119-2137` RTL |
| Frequency word | `phase = Hz × 2^32 / 122 880 000`. The Hz option bit has no decoder in this gateware | `Orion.v:826` RTL; Zeus `Protocol2Client.cs:131-141` |
| Tuning range | DC to 61.44 MHz (Nyquist of 122.88 MHz) | derived from `Orion.v:826` |
| Alex 48-bit word | RX section bits: 1 = 13 MHz HPF, 2 = 20 MHz HPF, 3 = 6 m preamp, 4 = 9.5 MHz HPF, 5 = 6.5 MHz HPF, 6 = 1.5 MHz HPF, 12 = HPF bypass, 14 = RX master-in; bits 16–31 mirror for RX1. TX section: 36 = 30/20 m LPF, 37 = 60/40 m, 38 = 80 m, 39 = 160 m, 40/41/42 = ANT1/2/3, **43 = T/R relay**, 45 = BPF bypass, 46 = 12/10 m, 47 = 17/15 m | `SPI.v:32-96` RTL |
| MkII BPF caveat | The 7000DLE MkII filter board needs the ANAN-7000 BPF constants; classic-Alex HPF bits select nothing and kill all RF | Zeus `Protocol2Client.cs:2314-2325`; spec App. D p.90 |
| PA / T-R gating | T/R reaches Alex only when `run & PA_enable & (PTT | Alex bit 11)` | `Orion.v:2139-2140` RTL |
| Attenuators | Two DAT-31, 0–31 dB, one per ADC; switch to the DUC-packet TX values while keyed | `Orion.v:2294-2295`, `Attenuator.v` RTL |
| DDC-specific packet | 1444 B to 1025. `[4]` ADC count, `[5]` dither bits, `[6]` random bits, `[7]` DDC enable mask (8 DDCs on this board), per-DDC 6 B at `17+6n`: ADC source, **sample rate in kHz BE** (48/96/192/384/768/1536), CIC, sample size 24. `[1363+j]` sync bits (PureSignal pair: `[1363]=0x02`) | `Rx_specific_C&C.v:41-90,175-186`, `receiver2.v:69-77`, `Orion.v:825` RTL |
| DDC assignment | DDC0/DDC1 are the PureSignal/diversity pair; user RX starts at **DDC2** | Zeus `Protocol2Client.cs:97-104,1676-1682` |
| DDC IQ packet | 1444 B from 1035+n: `[0..3]` per-DDC seq, `[4..11]` timestamp, `[12..13]` bits/sample, `[14..15]` samples (238), then 238 × (I int24 BE, Q int24 BE), scale 1/2^23. Sequence resets to 0 when `run` drops | `sdr_send.v:222-247,331-390` RTL |
| DUC-specific packet | 60 B to 1026. `[4]` DAC count 1; `[5]` bits: 0 EER, 1 CW/internal keyer, 2 reverse paddles, 3 iambic, 4 sidetone, 5 mode B, 6 strict spacing, 7 break-in; `[6]` sidetone level; `[7..8]` sidetone Hz; `[9]` WPM; `[10]` weight; `[11..12]` hang ms; `[13]` RF delay (clamp ≤ 900/WPM); `[14..15]` TX rate kHz; `[17]` CW ramp ms; `[50]` mic control (bit0 line-in, bit1 boost, bit2 mic PTT disable, bit3 tip/ring, bit4 bias); `[51]` line-in gain; `[52..59]` TX attenuators ADC7..ADC0 | `Tx_specific_C&C.v:23-90` RTL; Zeus `Protocol2Client.cs:2004-2074` |
| DUC IQ packet | 1444 B to 1029: `[0..3]` seq, then **240 samples** × (I int24 BE, Q int24 BE), full scale ±8 388 607. DAC rate fixed 192 kHz → 1.25 ms per packet → **800 packets/s** | `byte_to_48bits.v` RTL; spec NOTE2; Zeus `Protocol2Client.cs:1306-1344` |
| TX pacing | Model the radio FIFO: drain by wall clock at 192 kHz, hold when modelled fill > ~1250 samples; bursting a whole DSP block gives a pulsed carrier. Coarse Windows timers cap naive pacing near 380/s | Zeus `Protocol2Client.cs:1365-1472` |
| Mic stream | 132 B from 1026: seq + 64 × int16 BE at 48 kHz | `sdr_send.v:394-397` RTL |
| Speaker stream | To 1028: seq + 32-bit frames (16-bit L, 16-bit R) at 48 kHz; samples per packet **unconfirmed** (Zeus does not implement it) | `byte_to_32bits.v:11-22` RTL |
| Status packet | 60 B from 1025 every 200 ms (1 ms while PTT); after the 4-byte seq: `[0]` bit0 PTT-in, bit1 dot, bit2 dash, bit4 PLL lock, bit7 keyout (**post-2.1**, 2025-02-15; the 200 ms cadence and latched overload bits date from the same change — expect 50 ms and unlatched bits on 2.1.26); `[1]` ADC overload bits; `[2..3]` exciter power; `[10..11]` PA forward ADC; `[18..19]` PA reverse ADC; `[35..38]` ADC0/ADC1 max magnitude (**post-2.1**, 2026-03-17); `[45..46]` supply volts; `[47..54]` user ADCs; `[55]` digital inputs. **No temperature field found** | `CC_encoder.v` header RTL; Zeus `P2TelemetryReading.cs:22-40`; release notes |
| Watts / SWR | `V = (adc − 32)/4095 × 5.0; W = V²/0.12` for ANAN-7000DLE; `ρ = √(rev/fwd)`, `SWR = (1+ρ)/(1−ρ)`, forced to 1.0 below a minimum forward power | Zeus `Zeus.Contracts/RadioCalibration.cs:118-160`, `TxMetersService.cs:766-799` — **verify against the LP-500 before trusting** |
| PureSignal | Enable DDC0 + DDC1 at 192 kHz (ADC0 and the TX-DAC loopback), `[1363]=0x02` syncs them; the pair arrives interleaved on port 1035 as 12-byte sample pairs; Alex bit 11 selects the PS sample path | `Orion.v:1593,1756` RTL; Zeus `Protocol2Client.cs:1737-1758, 2965-3026` |
| Keyer | FPGA iambic keyer; `FPGA_PTT = IO5 && ((break_in && CW_PTT) || PC_PTT)`; PA bias follows PTT | `Orion.v:1548-1550, 2131, 818` RTL |
| Windows sockets | Disable `SIO_UDP_CONNRESET` and swallow WSAECONNRESET or a stray ICMP kills the IQ loop | Zeus `Protocol2Client.cs` (RX loop) |

## 2026-09-17: saved diversity restoration

No new wire facts: reuse the existing synchronized ADC0/ADC1 assignment and
frequency/BPF rules above. Initial command state must include diversity and
tuning for DDC0/1, since client start replaces any pre-connect state. PureSignal
temporarily owns the pair; releasing it must retain RX tuning. Pair IQ counts
as connection/liveness traffic even when DDC2 is disabled. This is a host state
restoration fix, verified by loopback packets; hardware retest pending.

## 2026-09-17: ANAN-7000DLE reflected-power conversion

Thetis `console.cs`, `computeAlexRevPower`, ANAN7000D case uses ADC offset 28,
5 V / 4095 counts, then squared voltage / 0.15 (HF) or / 0.7 (6 m). Forward
remains offset 32 and divisor 0.12. Both clamp negative voltage to zero.
Source: authorized local Thetis checkout `310b0d66a6a70a2a4198c32f736ed1f1659c058f`,
`Project Files/Source/Console/console.cs:26293-26329` and `26366-26402`.
This replaces the incorrect reuse of forward coefficients for reflected power;
no packet layout or transmit command changes. Loopback status regression uses
forward ADC 2048 and reflected ADC 1024 to distinguish the two conversions.

## 2026-09-17: calibration interpolation between voltage-detector anchors

Derived from the Thetis Alex bridge conversion cited above: watts =
((ADC - offset) * referenceVoltage / 4095)^2 / bridgeCoefficient. Therefore
sqrt(watts) is affine in detector counts; interpolate that amplitude between
measured anchors, then square. Direct linear interpolation of watts against
ADC overestimates intermediate power for this detector. The operator's 40 m
LP-500 49 W / app 55 W observation agrees with the saved-curve prediction
(ADC 2010: old 55.44 W, voltage-domain 49.32 W). This is a host calibration
calculation, not a change to wire fields or TX commands.

## 2026-09-17: two windows and multiple software slices (26.9.3.8)

No new packet format. Reuse `AnanProtocol::assignDdcs` (Thetis/Nereus provenance
in that function): ordinary windows occupy DDC2 and DDC3, both ADC0, at the
session rate; software slices do not allocate additional FPGA DDCs. DDC0/1 remain
the existing synchronized DIV/PS pair. Include DDC3 in startup and every restored
assignment after PS release. The DUC frequency and TX filter band follow the
operator-selected software slice, not necessarily RX1. No selection/restore keys
TX; all keying still uses AnanTxSessionController.

Shared ADC0 receive-filter policy is host composition over the existing
`alex::computeBpf1`/`computeLpf` tables: if the window centres select different
BPFs, send bypass `0x20` (Alex word bit 12); choose RX LPF from the higher centre.
The bypass mapping is already cited to Thetis `AlexFilterMap` and the MkII relay
layout above. Apply this to unkeyed wire state and restore normal RX filters when window 2
closes. For keyed PureSignal with TX on a different BPF band from RX1, also use
ADC0 BPF bypass so the receive preselector does not reject feedback. Authority:
NereusSDR `efd88e69b9dc94e2f34f8beed1e8c995f980ff60`,
`src/core/P2RadioConnection.cpp:2477-2490`, citing Thetis
`setBPF1ForOrionIISaturn` (MOX + PS bypass = `SetAlexHPFBits(0x20)`). This is a
host policy for the new cross-band case; same-band PS keeps its prior selection.
Do not mutate the saved RX filter state; unkey restores it. Loopback tests pin
DDC enable masks, frequency words, bypass and PS/DIV unkey. Actual multiband RF
and strong-signal behaviour remain unverified on hardware.
