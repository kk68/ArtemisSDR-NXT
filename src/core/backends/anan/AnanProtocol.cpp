// =================================================================
// src/core/backends/anan/AnanProtocol.cpp  (AetherSunSDR)
// =================================================================
//
// See AnanProtocol.h for the full provenance chain (NereusSDR ->
// Thetis) and the verbatim upstream licence headers, which apply to
// this file equally. Inline "From Thetis" citations carry the line
// numbers NereusSDR verified them against.
//
// =================================================================
// Modification history (AetherSunSDR):
//   2026-09-11 — Ported by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. See header.
// =================================================================

#include "AnanProtocol.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace AetherSDR::anan {

namespace {

// From network.c: internal writeBE32 pattern used throughout packet builders
void writeBE32(std::uint8_t* buf, std::size_t offset, std::uint32_t value) noexcept
{
    buf[offset]     = static_cast<std::uint8_t>((value >> 24) & 0xff);
    buf[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xff);
    buf[offset + 2] = static_cast<std::uint8_t>((value >> 8)  & 0xff);
    buf[offset + 3] = static_cast<std::uint8_t>( value        & 0xff);
}

std::uint32_t readBE32(const std::uint8_t* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 24)
         | (static_cast<std::uint32_t>(p[1]) << 16)
         | (static_cast<std::uint32_t>(p[2]) << 8)
         |  static_cast<std::uint32_t>(p[3]);
}

std::uint16_t readBE16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

void writePort(std::uint8_t* buf, std::size_t offset, int port) noexcept
{
    buf[offset]     = static_cast<std::uint8_t>((port >> 8) & 0xff);
    buf[offset + 1] = static_cast<std::uint8_t>(port & 0xff);
}

} // namespace

// ── Discovery ───────────────────────────────────────────────────────────────

std::array<std::uint8_t, kDiscoveryPacketSize> discoveryRequest() noexcept
{
    std::array<std::uint8_t, kDiscoveryPacketSize> packet{};
    packet[4] = 0x02;   // sdr_receive.v:80-107: command 2 = discovery
    return packet;
}

std::optional<DiscoveryReply> parseDiscoveryReply(
    std::span<const std::uint8_t> packet) noexcept
{
    // sdr_send.v:177-181. Bytes 0..3 are zero, byte 4 is 0x02 + run.
    if (packet.size() < kDiscoveryPacketSize) {
        return std::nullopt;
    }
    if (packet[4] != 0x02 && packet[4] != 0x03) {
        return std::nullopt;
    }
    DiscoveryReply reply;
    reply.status = packet[4];
    std::copy_n(packet.begin() + 5, 6, reply.mac.begin());
    reply.boardType       = packet[11];
    reply.protocolVersion = packet[12];
    reply.codeVersion     = packet[13];
    reply.ddcCount        = packet[20];
    reply.betaVersion     = packet[23];
    return reply;
}

// ── Phase word ──────────────────────────────────────────────────────────────

// From network.c:936-1005 [@501e3f5] — NCO phase word calculation.
// freq_hz * 2^32 / 122880000 (ANAN-G2 / OrionMKII clock rate).
// `factor` is Thetis' FreqCorrectionFactor (setup.cs:14036-14050); Thetis
// folds it into the frequency before Freq2PhaseWord (HPSDR/NetworkIO.cs:
// 251-254), so folding it here is byte-identical.
std::uint32_t hzToPhaseWord(std::uint64_t hz, double factor) noexcept
{
    const double correctedHz = static_cast<double>(hz) * factor;
    return static_cast<std::uint32_t>((correctedHz * 4294967296.0) / kMasterClockHz);
}

void stampSequence(std::uint8_t* packet, std::uint32_t sequence) noexcept
{
    writeBE32(packet, 0, sequence);
}

// ── CmdGeneral (60 bytes) ───────────────────────────────────────────────────

// Porting from Thetis CmdGeneral() network.c:821-909 [@501e3f5]
void composeGeneral(const CommandState& s,
                    std::array<std::uint8_t, kGeneralPacketSize>& buf) noexcept
{
    buf.fill(0);
    // From Thetis network.c:826 [@501e3f5]
    buf[4] = 0x00;  // Command

    // From Thetis network.c:839-857 [@501e3f5] — PC outbound source ports
    writePort(buf.data(), 5,  s.portBase + 0);   // Rx Specific #1025
    writePort(buf.data(), 7,  s.portBase + 1);   // Tx Specific #1026
    writePort(buf.data(), 9,  s.portBase + 2);   // High Priority from PC #1027
    writePort(buf.data(), 13, s.portBase + 3);   // Rx Audio #1028
    writePort(buf.data(), 15, s.portBase + 4);   // Tx0 IQ #1029

    // From Thetis network.c:860-875 [@501e3f5] — radio outbound source ports
    writePort(buf.data(), 11, s.portBase + 0);   // High Priority to PC #1025
    writePort(buf.data(), 17, s.portBase + 10);  // Rx0 DDC IQ #1035
    writePort(buf.data(), 19, s.portBase + 1);   // Mic Samples #1026
    writePort(buf.data(), 21, s.portBase + 2);   // Wideband ADC0 #1027

    // From Thetis network.c:878-888 [@501e3f5] — Wideband settings
    buf[23] = s.widebandEnableMask;
    buf[24] = static_cast<std::uint8_t>((s.wbSamplesPerPacket >> 8) & 0xff);
    buf[25] = static_cast<std::uint8_t>( s.wbSamplesPerPacket       & 0xff);
    buf[26] = static_cast<std::uint8_t>(s.wbSampleSize);
    buf[27] = static_cast<std::uint8_t>(s.wbUpdateRate);
    buf[28] = static_cast<std::uint8_t>(s.wbPacketsPerFrame);

    // From Thetis network.c:896 [@501e3f5] — 0x08 = bit[3] "freq or phase word".
    // The Orion MkII gateware never decodes this bit (General_CC.v:137-140);
    // frequencies are always phase words. Kept for Thetis byte parity.
    buf[37] = 0x08;

    // From Thetis network.c:898 [@501e3f5] — watchdog timer (Orion.v:855-871)
    buf[38] = s.watchdog ? 0x01 : 0x00;

    // From Thetis network.c:904 [@501e3f5] — PA enable. NereusSDR carries
    // this inverted as p2TxPa ("PA off"); paEnabled is the plain sense.
    buf[58] = s.paEnabled ? 0x01 : 0x00;

    // From Thetis network.c:906 [@501e3f5] — Alex enable (BPF board)
    buf[59] = 0x03;  // Enable both Alex0 and Alex1
}

// ── CmdHighPriority (1444 bytes) ────────────────────────────────────────────

// Porting from Thetis CmdHighPriority() network.c:913-1063 [@501e3f5]
void composeHighPriority(const CommandState& s,
                         std::array<std::uint8_t, kHighPriorityPacketSize>& buf) noexcept
{
    buf.fill(0);
    // From Thetis network.c:924-925 [@501e3f5]
    // packetbuf[4] = (prn->tx[0].ptt_out << 1 | prn->run) & 0xff;
    buf[4] = static_cast<std::uint8_t>(((s.ptt ? 1 : 0) << 1 | (s.running ? 1 : 0)) & 0xff);

    // From Thetis network.c:931-933 [@501e3f5]
    buf[5] = static_cast<std::uint8_t>(((s.dash ? 1 : 0) << 2 | (s.dot ? 1 : 0) << 1
                                        | (s.cwx ? 1 : 0)) & 0x7);

    // From Thetis network.c:936-1005 [@501e3f5] — RX phase words, 4 bytes each.
    // PureSignal override (network.c:936-945 [v2.10.3.13]): while keyed with
    // PureSignal running, DDC0 and DDC1 down-convert at the TX frequency so
    // the feedback pair is at baseband.
    const bool psFreqOverride = s.ptt && s.pureSignalRun;
    const std::uint32_t txPhaseWord = hzToPhaseWord(s.txFreqHz, s.freqCorrectionFactor);
    for (int i = 0; i < kMaxDdc; ++i) {
        const std::size_t offset = 9 + static_cast<std::size_t>(i) * 4;
        const std::uint32_t phaseWord = (psFreqOverride && (i == 0 || i == 1))
            ? txPhaseWord
            : hzToPhaseWord(s.rxFreqHz[static_cast<std::size_t>(i)], s.freqCorrectionFactor);
        writeBE32(buf.data(), offset, phaseWord);
    }

    // From Thetis network.c:1008-1011 [@501e3f5] — TX0 frequency (phase word)
    writeBE32(buf.data(), 329, txPhaseWord);

    // From Thetis network.c:1014 [@501e3f5]
    buf[345] = static_cast<std::uint8_t>(s.driveLevel);

    // From Thetis network.c:1037-1038 [@501e3f5] — Mercury Attenuator / preamp
    buf[1403] = static_cast<std::uint8_t>((s.rx1Preamp ? 1 : 0) << 1 | (s.rxPreamp[0] ? 1 : 0));

    // From Thetis network.c:1055-1057 [@501e3f5] — Step Attenuators
    buf[1442] = static_cast<std::uint8_t>(s.rxStepAttn[1]);
    buf[1443] = static_cast<std::uint8_t>(s.rxStepAttn[0]);
    // While keyed with the PA enabled the receivers sit behind the thrown
    // T/R relay with the transmitter's leakage on the ADC inputs, so both
    // step attenuators park at 31 dB for the duration. pihpsdr
    // new_protocol.c new_protocol_high_priority():
    //   if (xmit && local_pa_enabled) { [1442] = 31; [1443] = 31; }
    // (Thetis: "ATT on TX", default 31 dB). Bench 2026-09-14 (KK68): before
    // this the radio keyed at 200 W with the receive attenuation still in
    // place, which is what "still receiving in MOX" looked like.
    if (s.mox && s.paEnabled) {
        buf[1442] = 31;
        buf[1443] = 31;
    }
    // PureSignal: ADC0 is the PA feedback while keyed (Thetis keeps DDC0 on
    // ADC0, console.cs:8265-8274), so its keyed attenuation is the feedback
    // level control, not the 31 dB park. pihpsdr new_protocol.c:
    //   if (xmit && transmitter->puresignal) [..] = transmitter->attenuation;
    if (s.mox && s.pureSignalRun) {
        buf[1443] = static_cast<std::uint8_t>(s.psFeedbackAttDb & 0x1f);
    }

    // Alex filter/antenna registers (bytes 1428-1435)
    // From Thetis ChannelMaster/network.c:1040-1050 [@501e3f5]
    writeBE32(buf.data(), 1432, buildAlex0(s));
    writeBE32(buf.data(), 1428, buildAlex1(s));
}

// ── CmdRx (1444 bytes) ──────────────────────────────────────────────────────

// Porting from Thetis CmdRx() network.c:1066-1179 [@501e3f5]
void composeRxSpecific(const CommandState& s,
                       std::array<std::uint8_t, kRxSpecificPacketSize>& buf) noexcept
{
    buf.fill(0);
    // From Thetis network.c:1074 [@501e3f5]
    buf[4] = static_cast<std::uint8_t>(s.numAdc);

    // From Thetis network.c:1080-1090 [@501e3f5] — Dither / Random
    auto bits3 = [](const std::array<bool, 3>& b) {
        return static_cast<std::uint8_t>(((b[2] ? 1 : 0) << 2 | (b[1] ? 1 : 0) << 1
                                          | (b[0] ? 1 : 0)) & 0x7);
    };
    buf[5] = bits3(s.dither);
    buf[6] = bits3(s.random);

    // From Thetis network.c:1097-1103 [@501e3f5] — Enable bitmask
    std::uint8_t enable = 0;
    for (int i = 0; i < kMaxDdc; ++i) {
        if (s.ddcEnable[static_cast<std::size_t>(i)]) {
            enable = static_cast<std::uint8_t>(enable | (1u << i));
        }
    }
    buf[7] = enable;

    // From Thetis network.c:1106-1169 [@501e3f5] — Per-RX config, 6 bytes each
    // from byte 17: ADC, sample rate (kHz BE), bit depth.
    for (int i = 0; i < kMaxDdc; ++i) {
        const std::size_t base = 17 + static_cast<std::size_t>(i) * 6;
        const std::size_t idx = static_cast<std::size_t>(i);
        buf[base]     = static_cast<std::uint8_t>(s.ddcAdc[idx]);
        buf[base + 1] = static_cast<std::uint8_t>((s.ddcRateKhz[idx] >> 8) & 0xff);
        buf[base + 2] = static_cast<std::uint8_t>( s.ddcRateKhz[idx]       & 0xff);
        buf[base + 5] = static_cast<std::uint8_t>(s.ddcBitDepth[idx]);
    }

    // From Thetis network.c:1172 [@501e3f5]
    buf[1363] = s.ddcSync;
}

// ── CmdTx (60 bytes) ────────────────────────────────────────────────────────

// Porting from Thetis CmdTx() network.c:1181-1248 [@501e3f5]
void composeTxSpecific(const CommandState& s,
                       std::array<std::uint8_t, kTxSpecificPacketSize>& buf) noexcept
{
    buf.fill(0);
    // From Thetis network.c:1188 [@501e3f5]
    buf[4] = static_cast<std::uint8_t>(s.numDac);

    // From Thetis network.c:1199 [@501e3f5] — CW mode control
    buf[5] = s.cwModeControl;

    // From Thetis network.c:1202-1216 [@501e3f5]
    buf[6]  = static_cast<std::uint8_t>(s.cwSidetoneLevel);
    buf[7]  = static_cast<std::uint8_t>((s.cwSidetoneFreq >> 8) & 0xff);
    buf[8]  = static_cast<std::uint8_t>( s.cwSidetoneFreq       & 0xff);
    buf[9]  = static_cast<std::uint8_t>(s.cwKeyerSpeed);
    buf[10] = static_cast<std::uint8_t>(s.cwKeyerWeight);
    buf[11] = static_cast<std::uint8_t>((s.cwHangDelay >> 8) & 0xff);
    buf[12] = static_cast<std::uint8_t>( s.cwHangDelay       & 0xff);
    buf[13] = static_cast<std::uint8_t>(s.cwRfDelay);

    // From Thetis network.c:1218-1220 [@501e3f5] — TX0 sampling rate (kHz)
    buf[14] = static_cast<std::uint8_t>((s.txSamplingRateKhz >> 8) & 0xff);
    buf[15] = static_cast<std::uint8_t>( s.txSamplingRateKhz       & 0xff);

    // From Thetis network.c:1222 [@501e3f5]
    buf[17] = static_cast<std::uint8_t>(s.cwEdgeLength & 0xff);

    // From Thetis network.c:1224-1226 [@501e3f5] — TX0 phase shift
    buf[26] = static_cast<std::uint8_t>((s.txPhaseShift >> 8) & 0xff);
    buf[27] = static_cast<std::uint8_t>( s.txPhaseShift       & 0xff);

    // From Thetis network.c:1234 [@501e3f5] — Mic control
    buf[50] = s.micControl;

    // From Thetis network.c:1236 [@501e3f5]
    buf[51] = static_cast<std::uint8_t>(s.micLineInGain);

    // From Thetis network.c:1238-1242 [@501e3f5] — Step attenuators on TX
    buf[57] = static_cast<std::uint8_t>(s.txStepAttn[2]);
    buf[58] = static_cast<std::uint8_t>(s.txStepAttn[1]);
    buf[59] = static_cast<std::uint8_t>(s.txStepAttn[0]);
    // The gateware applies these on its own the moment PTT goes down, so
    // they are the first line of receiver protection; the high-priority
    // override above is the second. pihpsdr new_protocol_transmit_specific():
    //   if (!txband->disablePA && pa_enabled) { [58] = 31; [59] = 31; }
    if (s.paEnabled) {
        buf[58] = 31;
        buf[59] = 31;
    }
    // pihpsdr: if (transmitter->puresignal) [59] = transmitter->attenuation;
    if (s.pureSignalRun) {
        buf[59] = static_cast<std::uint8_t>(s.psFeedbackAttDb & 0x1f);
    }
}

// ── Alex register builders ──────────────────────────────────────────────────

namespace {

// LPF bits — from Thetis netInterface.c:682-726 [@501e3f5]
// Bits map: 30_20[20], 60_40[21], 80[22], 160[23], 6[29], 12_10[30], 17_15[31]
std::uint32_t lpfRegisterBits(std::uint8_t lpf) noexcept
{
    std::uint32_t reg = 0;
    if (lpf & 0x01) { reg |= (1u << 20); }  // 30/20m
    if (lpf & 0x02) { reg |= (1u << 21); }  // 60/40m
    if (lpf & 0x04) { reg |= (1u << 22); }  // 80m
    if (lpf & 0x08) { reg |= (1u << 23); }  // 160m
    if (lpf & 0x10) { reg |= (1u << 29); }  // 6m
    if (lpf & 0x20) { reg |= (1u << 30); }  // 12/10m
    if (lpf & 0x40) { reg |= (1u << 31); }  // 17/15m
    return reg;
}

// HPF bits — from Thetis netInterface.c:605-621 [@501e3f5]
// Bits map: 13MHz[1], 20MHz[2], 6M_preamp[3], 9.5MHz[4], 6.5MHz[5], 1.5MHz[6],
// Bypass[12]. On the MkII bank the same bits select band-pass filters.
std::uint32_t hpfRegisterBits(std::uint8_t hpf, bool includeBypass) noexcept
{
    std::uint32_t reg = 0;
    if (hpf & 0x01) { reg |= (1u << 1);  }  // 13 MHz
    if (hpf & 0x02) { reg |= (1u << 2);  }  // 20 MHz
    if (hpf & 0x04) { reg |= (1u << 4);  }  // 9.5 MHz
    if (hpf & 0x08) { reg |= (1u << 5);  }  // 6.5 MHz
    if (hpf & 0x10) { reg |= (1u << 6);  }  // 1.5 MHz
    if (includeBypass && (hpf & 0x20)) { reg |= (1u << 12); }  // Bypass
    if (hpf & 0x40) { reg |= (1u << 3);  }  // 6M preamp
    return reg;
}

std::uint32_t antennaBits(int antenna) noexcept
{
    // From Thetis netInterface.c:479-485 [@501e3f5]: ANT1..3 -> bits 24..26
    switch (antenna & 0x03) {
    case 0x01: return 1u << 24;
    case 0x02: return 1u << 25;
    case 0x03: return 1u << 26;
    default:   return 0;
    }
}

} // namespace

// Build Alex0 32-bit register (bytes 1432-1435 in CmdHighPriority).
// From Thetis ChannelMaster/network.h:263-358 bpfilter struct [@501e3f5]
std::uint32_t buildAlex0(const CommandState& s) noexcept
{
    std::uint32_t reg = antennaBits(s.rxAntenna);

    // 3M-1a: bit 27 _TR_Relay + bit 18 _trx_status during MOX so the radio
    // physically routes the antenna to the TX path.
    // From Thetis network.h:290,300 [v2.10.3.13]; deskhpsdr alex.h:91-96.
    if (s.mox) {
        reg |= (1u << 27);  // _TR_Relay   (ALEX_TX_RELAY)
        reg |= (1u << 18);  // _trx_status (ALEX_PS_BIT)
    }

    // RX-only antenna mux. From Thetis netInterface.c:479-481 + network.h:279-282
    const int rxOnlyBits = s.rxOnlyAntenna & 0x03;
    if (rxOnlyBits == 0x01) {
        reg |= (1u << 10);  // _Rx_1_In  (EXT2)
    } else if (rxOnlyBits == 0x02) {
        reg |= (1u <<  9);  // _Rx_2_In  (EXT1)
    } else if (rxOnlyBits == 0x03) {
        reg |= (1u <<  8);  // _XVTR_Rx_In
    }

    // RX bypass / RX MASTER IN SEL relay encoding — NereusSDR issue #257.
    // From Thetis ChannelMaster/netInterface.c:461-477 [v2.10.3.13]:
    //   if (mkiibpf) {
    //       if (rx_only_ant == 1 || tx) { _Rx_1_Out = rx_out; _10_dB_Atten = 0; }
    //       else                        { _Rx_1_Out = 0;      _10_dB_Atten = rx_out; }
    //   } else { _Rx_1_Out = rx_out; }
    // Bit 11 is RL17 (RX BYPASS OUT); bit 14 is RL22 (RX MASTER IN SEL) on
    // the MkII BPF board, which is what this radio carries.
    if (s.mkiiBpf) {
        const bool ext2OrTx = (rxOnlyBits == 0x01) || s.mox;
        if (s.rxOut) {
            reg |= ext2OrTx ? (1u << 11) : (1u << 14);
        }
    } else if (s.rxOut) {
        reg |= (1u << 11);
    }

    // Alex0's low-pass: the receive selection while receiving, the transmit
    // selection while keyed. From Thetis netInterface.c:705-719 [v2.10.3.15]
    //   if (isMox || !isTX) { ... AlexLPFMask = bits; }
    reg |= lpfRegisterBits(s.mox ? s.lpfBitsTx : s.lpfBitsRx);

    // ADC0's preselector, bypass included.
    reg |= hpfRegisterBits(s.hpfBits, true);
    return reg;
}

// Build Alex1 32-bit register (bytes 1428-1431 in CmdHighPriority).
// From Thetis ChannelMaster/network.h bpfilter2 struct [@501e3f5]
std::uint32_t buildAlex1(const CommandState& s) noexcept
{
    std::uint32_t reg = 0;

    // ANAN-G2E bench-fix 2026-05-23 (NereusSDR): Alex1 bit 18 MIRRORS Alex0's
    // bit 27 (netInterface.c:381 [v2.10.3.13]); Alex1 never sets bit 27.
    // Bit 8 (_rx2_gnd) fires on MOX per console.cs:29091 HdwMOXChanged with
    // the bpf2_gnd default of true (console.cs:10903).
    if (s.mox) {
        reg |= (1u << 18);  // _trx_status mirrors Alex0's _TR_Relay
        reg |= (1u << 8);   // _rx2_gnd (BPF2 ground during TX)
    }

    // TX antenna — same encoding as RX but in Alex1 [@501e3f5]
    reg |= antennaBits(s.txAntenna);

    // The TRANSMIT low-pass, from the transmit frequency, never Alex0's
    // receive selection. netInterface.c:688-704, console.cs:15464-15468.
    // Upstream inline attribution preserved verbatim (console.cs:15471):
    //   if (MOX)//[2.10.3.13]MW0LGE
    reg |= lpfRegisterBits(s.lpfBitsTx);

    // HPF: ADC1's own decision when there is one; otherwise mirror ADC0
    // WITHOUT the bypass bit (netInterface.c:634-651, the PS-FB bypass at
    // console.cs:6957 only fires SetAlexHPFBits, i.e. Alex0).
    // Upstream inline attribution preserved verbatim (console.cs:15441):
    //   HardwareSpecific.Model == HPSDRModel.REDPITAYA) //DH1KLM
    const bool haveAdc1Decision = (s.hpfBitsAdc1 >= 0);
    const std::uint8_t hpf1 = haveAdc1Decision
        ? static_cast<std::uint8_t>(s.hpfBitsAdc1)
        : static_cast<std::uint8_t>(s.hpfBits & ~0x20u);
    reg |= hpfRegisterBits(hpf1, haveAdc1Decision);
    return reg;
}

// ── Alex filter map ─────────────────────────────────────────────────────────

namespace alex {

// From Thetis console.cs:6830-6942 [@501e3f5]
// Upstream tags preserved: //N1GP (from cited console.cs:6830) [v2.10.3.15]
// Upstream inline attribution preserved verbatim:
//   :6830  || (HardwareSpecific.Hardware == HPSDRHW.HermesIII)) //DK1HLM
std::uint8_t computeHpf(double freqMhz) noexcept
{
    if (freqMhz < 1.5)  { return 0x20; }    // bypass
    if (freqMhz < 6.5)  { return 0x10; }    // 1.5 MHz HPF
    if (freqMhz < 9.5)  { return 0x08; }    // 6.5 MHz HPF
    if (freqMhz < 13.0) { return 0x04; }    // 9.5 MHz HPF
    if (freqMhz < 20.0) { return 0x01; }    // 13 MHz HPF
    if (freqMhz < 50.0) { return 0x02; }    // 20 MHz HPF
    return 0x40;                             // 6m preamp
}

// From Thetis console.cs:6953-7067 setBPF1ForOrionIISaturn [v2.10.3.15]
// Crossovers are the shipped defaults of Thetis' BPF1_* Setup spinners
// (setup.designer.cs:24982-25527); deskhpsdr new_protocol.c:1314-1327 lands
// on the same values. Thetis bypasses above BPF1_6End (61.44 MHz).
std::uint8_t computeBpf1(double freqMhz) noexcept
{
    if (freqMhz < 1.5)    { return 0x20; }   // below the bank: bypass
    if (freqMhz < 2.1)    { return 0x10; }   // 160m BPF
    if (freqMhz < 5.5)    { return 0x08; }   // 80/60m BPF
    if (freqMhz < 11.0)   { return 0x04; }   // 40/30m BPF
    if (freqMhz < 22.0)   { return 0x01; }   // 20/17/15m BPF
    if (freqMhz < 35.0)   { return 0x02; }   // 12/10m BPF
    if (freqMhz <= 61.44) { return 0x40; }   // 6m BPF + LNA
    return 0x20;                              // above the bank: bypass
}

// From Thetis console.cs:7168-7234 [@501e3f5] — board-independent TX low-pass
std::uint8_t computeLpf(double freqMhz) noexcept
{
    if (freqMhz < 2.0)   { return 0x08; }   // 160m LPF
    if (freqMhz < 4.0)   { return 0x04; }   // 80m LPF
    if (freqMhz < 7.3)   { return 0x02; }   // 60/40m LPF
    if (freqMhz < 14.35) { return 0x01; }   // 30/20m LPF
    if (freqMhz < 21.45) { return 0x40; }   // 17/15m LPF
    if (freqMhz < 29.7)  { return 0x20; }   // 12/10m LPF
    return 0x10;                             // 6m LPF
}

// From Thetis console.cs:15487-15498 UpdateAlexTXFilter [v2.10.3.15]
double receiveLpfFrequencyMhz(double rx1Mhz, double rx2Mhz,
                              bool rx2Live, bool rx2PreampPresent) noexcept
{
    if (!rx2PreampPresent && rx2Live) {
        return (rx1Mhz > rx2Mhz) ? rx1Mhz : rx2Mhz;
    }
    return rx1Mhz;
}

} // namespace alex

// ── DDC assignment ──────────────────────────────────────────────────────────

// Mirrors Thetis console.cs:8220-8303 [v2.10.3.15] UpdateDDCs() G2-class
// branch via NereusSDR P2CodecOrionMkII::applyDdcAssignment.
// Slice-to-DDC mapping (2-ADC, 7 DDCs): stream 0 -> DDC2, stream 1 -> DDC3,
// streams 2..4 -> DDC4..6 (NereusSDR extension into Thetis' idle slots).
// DDC0/DDC1 are reserved for the PureSignal feedback / diversity pair.
// From Thetis console.cs:8199 [v2.10.3.15]: int DDC0 = 1, DDC1 = 2, DDC2 = 4, DDC3 = 8;
// [2.10.3.13]MW0LGE p1 !   (console.cs:8247, P1-only Rate[0] path; tag preserved)
// //DH1KLM                 (console.cs:8305, tag preserved)
DdcAssignment assignDdcs(const CommandState& s,
                         const std::array<SliceConfig, 5>& slices) noexcept
{
    DdcAssignment a{};
    // From Thetis cmaster.cs:425 [v2.10.3.15]: private static int ps_rate = 192000;
    static constexpr int kPsRate = 192000;
    static constexpr int kStreamToDdc[5] = {2, 3, 4, 5, 6};

    // From Thetis console.cs:8249 [v2.10.3.15]:
    //   cntrl1 = rx_adc_ctrl1 & 0xff;  cntrl2 = rx_adc_ctrl2 & 0x3f;
    a.adcCtrl1 = static_cast<int>(s.adcCtrl & 0xff);
    a.adcCtrl2 = static_cast<int>((s.adcCtrl >> 8) & 0x3f);

    for (int i = 0; i < 5; ++i) {
        const SliceConfig& slice = slices[static_cast<std::size_t>(i)];
        if (!slice.live) { continue; }
        const int ddc = kStreamToDdc[i];
        a.streamDdc[static_cast<std::size_t>(i)] = ddc;
        a.ddcEnable |= (1 << ddc);
        // From Thetis console.cs:8248 [v2.10.3.15]: Rate[2] = rx1_rate;
        // From Thetis console.cs:8302 [v2.10.3.15]: Rate[3] = rx2_rate;
        a.rate[static_cast<std::size_t>(ddc)] = slice.sampleRateHz;

        // NereusSDR-original policy (Phase 3F §16): EXT1/EXT2 feed the second
        // chain, so those slices land on ADC1; ANT1/2/3 and BYPS stay on ADC0.
        // Bit layout is Thetis' (setup.cs:16935-16944): DDCn uses bits 2n+1:2n
        // of cntrl1 for n<4 and of cntrl2 for n>=4; 00=ADC0, 01=ADC1, 10=ADC2.
        const int ant = slice.antennaIndex;
        const int adc = (ant == 4 || ant == 5) ? 1 : 0;
        if (ddc < 4) {
            a.adcCtrl1 = (a.adcCtrl1 & ~(3 << (ddc * 2))) | (adc << (ddc * 2));
        } else {
            const int sh = (ddc - 4) * 2;
            a.adcCtrl2 = (a.adcCtrl2 & ~(3 << sh)) | (adc << sh);
        }
        ++a.nDdc;
    }

    // PureSignal override. Thetis console.cs:8265-8274 [v2.10.3.15]:
    //   DDCEnable = DDC0 + DDC2; SyncEnable = DDC1; Rate[0] = Rate[1] = ps_rate;
    //   cntrl1 = (rx_adc_ctrl1 & 0xf3) | 0x08;   // DDC1 -> ADC2 (PA feedback)
    // DDC1 belongs in SyncEnable only (NereusSDR PR #293 review): naming it
    // in DDCEnable too makes the radio stream it twice.
    if (s.pureSignalRun && s.mox) {
        a.ddcEnable |= 0x01;
        a.syncEnable |= 0x02;
        a.rate[0] = kPsRate;
        a.rate[1] = kPsRate;
        a.adcCtrl1 = (a.adcCtrl1 & 0xf3) | 0x08;
        a.psFwdDdc = 0;
        a.psRevDdc = 1;
        a.nDdc += 2;
    } else if (s.diversity) {
        // Thetis console.cs:8232-8240 / 8287-8295 [v2.10.3.15]:
        //   DDCEnable = DDC0; SyncEnable = DDC1; Rate[0] = Rate[1] = rx1_rate;
        //   DDC0 on ADC0, DDC1 on ADC1 (cntrl1 bits 3:2 = 01), the pair
        //   interleaved in DDC0's packets (pihpsdr new_protocol.c:1442).
        a.ddcEnable &= ~0x04;
        a.ddcEnable |= 0x01;
        a.syncEnable |= 0x02;
        a.adcCtrl1 = (a.adcCtrl1 & 0xf0) | 0x04;
        if (slices[0].live) {
            a.rate[0] = slices[0].sampleRateHz;
            a.rate[1] = slices[0].sampleRateHz;
            a.rate[2] = 0;
            a.streamDdc[0] = 0;
            --a.nDdc;
        }
        a.nDdc += 2;
    }
    return a;
}

std::array<std::uint8_t, kDiscoveryPacketSize> setIpRequest(
    const std::array<std::uint8_t, 6>& mac, std::uint32_t ipv4) noexcept
{
    std::array<std::uint8_t, kDiscoveryPacketSize> buf{};
    buf[4] = 0x03;
    for (std::size_t i = 0; i < mac.size(); ++i) buf[5 + i] = mac[i];
    buf[11] = static_cast<std::uint8_t>((ipv4 >> 24) & 0xff);
    buf[12] = static_cast<std::uint8_t>((ipv4 >> 16) & 0xff);
    buf[13] = static_cast<std::uint8_t>((ipv4 >> 8) & 0xff);
    buf[14] = static_cast<std::uint8_t>(ipv4 & 0xff);
    return buf;
}

void combineDiversity(const float* reference, const float* other, int pairs,
                      float cosGain, float sinGain, std::complex<float>* out) noexcept
{
    for (int i = 0; i < pairs; ++i) {
        const float i1 = other[2 * i], q1 = other[2 * i + 1];
        out[i] = std::complex<float>(reference[2 * i]     + (cosGain * i1 - sinGain * q1),
                                     reference[2 * i + 1] + (sinGain * i1 + cosGain * q1));
    }
}

void applyAssignment(CommandState& s, const DdcAssignment& a) noexcept
{
    for (int ddc = 0; ddc < kMaxDdc; ++ddc) {
        const std::size_t idx = static_cast<std::size_t>(ddc);
        s.ddcEnable[idx] = (a.ddcEnable & (1 << ddc)) != 0;
        if (a.rate[idx] > 0) {
            s.ddcRateKhz[idx] = a.rate[idx] / 1000;
        }
        s.ddcAdc[idx] = ddc < 4 ? (a.adcCtrl1 >> (ddc * 2)) & 0x3
                                : (a.adcCtrl2 >> ((ddc - 4) * 2)) & 0x3;
        s.ddcBitDepth[idx] = 24;
    }
    s.ddcSync = static_cast<std::uint8_t>(a.syncEnable & 0xff);
    s.adcCtrl = static_cast<std::uint16_t>((a.adcCtrl1 & 0xff) | ((a.adcCtrl2 & 0x3f) << 8));
}

// ── Stream decoders / encoders ──────────────────────────────────────────────

// From Thetis ReadUDPFrame:509-512 (sequence) and ReadThreadMainLoop:790-806
// (24-bit to float): sample = (b0<<24 | b1<<16 | b2<<8) / 2^31, which is the
// sign-extended int24 divided by 2^23.
bool decodeDdcIqPacket(std::span<const std::uint8_t> packet, DdcIqPacket& out) noexcept
{
    if (packet.size() != kDdcIqPacketSize) {
        return false;
    }
    out.sequence = readBE32(packet.data());
    out.samples  = kDdcSamplesPerPacket;
    const std::uint8_t* iqData = packet.data() + 16;
    for (int i = 0, k = 0; i < kDdcSamplesPerPacket; ++i, k += 6) {
        const std::int32_t iVal = static_cast<std::int32_t>(
            (static_cast<std::uint32_t>(iqData[k + 0]) << 24)
            | (static_cast<std::uint32_t>(iqData[k + 1]) << 16)
            | (static_cast<std::uint32_t>(iqData[k + 2]) << 8));
        const std::int32_t qVal = static_cast<std::int32_t>(
            (static_cast<std::uint32_t>(iqData[k + 3]) << 24)
            | (static_cast<std::uint32_t>(iqData[k + 4]) << 16)
            | (static_cast<std::uint32_t>(iqData[k + 5]) << 8));
        out.iq[static_cast<std::size_t>(2 * i)]     = static_cast<float>(iVal) / 2147483648.0f;
        out.iq[static_cast<std::size_t>(2 * i + 1)] = static_cast<float>(qVal) / 2147483648.0f;
    }
    return true;
}

// Mirrors the Thetis ChannelMaster xrouter de-interleave at router.c:91-103
// [v2.10.3.13]: each 6-byte pair is one sample of one stream, streams cycle
// in ascending order. Output layout: stream 0's pairs, then stream 1's, ...
void deinterleaveSyncStreams(const DdcIqPacket& packet, int streams,
                             std::span<float> out) noexcept
{
    if (streams <= 0) { return; }
    const int sps = packet.samples / streams;
    if (out.size() < static_cast<std::size_t>(streams * sps * 2)) { return; }
    for (int s = 0; s < streams; ++s) {
        for (int i = 0; i < sps; ++i) {
            const std::size_t src = static_cast<std::size_t>(2 * (streams * i + s));
            const std::size_t dst = static_cast<std::size_t>(2 * (s * sps + i));
            out[dst]     = packet.iq[src];
            out[dst + 1] = packet.iq[src + 1];
        }
    }
}

// From Thetis network.c:686-748 [@501e3f5]. Thetis strips the 4-byte
// sequence (memcpy(bufp, readbuf+4, 56)), so ReadBufp[N] = packet[N+4].
std::optional<HighPriorityStatus> decodeStatusPacket(
    std::span<const std::uint8_t> packet) noexcept
{
    if (packet.size() < kStatusPacketSize) {
        return std::nullopt;
    }
    const std::uint8_t* body = packet.data() + 4;
    HighPriorityStatus st;
    st.sequence     = readBE32(packet.data());
    st.ptt          = (body[0] & 0x01) != 0;   // network.c:686-689
    st.dot          = (body[0] & 0x02) != 0;
    st.dash         = (body[0] & 0x04) != 0;
    st.adcOverload  = body[1];                 // network.c:695-708
    st.exciterPower = readBE16(body + 2);      // network.c:714 AIN5
    st.forwardPower = readBE16(body + 10);     // network.c:715 AIN1
    st.reversePower = readBE16(body + 18);     // network.c:716 AIN2
    st.supplyVolts  = readBE16(body + 45);     // network.c:738
    st.userAdc1     = readBE16(body + 51);     // network.c:746 AIN4
    st.userAdc0     = readBE16(body + 53);     // network.c:747 AIN3
    return st;
}

// From Thetis network.c:761-772 [v2.10.3.13] via NereusSDR decodeMicFrame132:
// (b0<<24 | b1<<16) / 2^31 == int16 / 32768.
bool decodeMicPacket(std::span<const std::uint8_t> packet, std::uint32_t& sequence,
                     std::array<float, kMicSamplesPerPacket>& samples) noexcept
{
    if (packet.size() != kMicPacketSize) {
        return false;
    }
    sequence = readBE32(packet.data());
    for (int s = 0; s < kMicSamplesPerPacket; ++s) {
        const std::size_t off = 4 + static_cast<std::size_t>(s) * 2;
        const std::int16_t v = static_cast<std::int16_t>(
            (static_cast<std::uint16_t>(packet[off]) << 8) | packet[off + 1]);
        samples[static_cast<std::size_t>(s)] = static_cast<float>(v) / 32768.0f;
    }
    return true;
}

// 1444 bytes: 4-byte BE sequence + 240 x 6-byte samples. Float -> int24
// clamps to ±8388607 (0x7FFFFF): scaling by 2^23 would wrap +1.0 to a
// negative full-scale spike. deskhpsdr new_protocol.c:2795-2816 [@120188f].
void encodeDucIqPacket(std::uint32_t sequence, std::span<const float> iqPairs,
                       std::array<std::uint8_t, kDucIqPacketSize>& out) noexcept
{
    out.fill(0);
    writeBE32(out.data(), 0, sequence);
    auto toInt24 = [](float v) -> std::int32_t {
        const float scaled = v * 8388607.0f;
        if (!(scaled == scaled))  { return 0; }          // NaN
        if (scaled >= 8388607.0f)  { return  8388607; }
        if (scaled <= -8388607.0f) { return -8388607; }
        return static_cast<std::int32_t>(scaled);
    };
    const int pairs = std::min(kDucSamplesPerPacket,
                               static_cast<int>(iqPairs.size() / 2));
    for (int s = 0; s < pairs; ++s) {
        const std::int32_t i24 = toInt24(iqPairs[static_cast<std::size_t>(2 * s)]);
        const std::int32_t q24 = toInt24(iqPairs[static_cast<std::size_t>(2 * s + 1)]);
        const std::size_t off = 4 + static_cast<std::size_t>(s) * 6;
        out[off]     = static_cast<std::uint8_t>((i24 >> 16) & 0xff);
        out[off + 1] = static_cast<std::uint8_t>((i24 >> 8)  & 0xff);
        out[off + 2] = static_cast<std::uint8_t>( i24        & 0xff);
        out[off + 3] = static_cast<std::uint8_t>((q24 >> 16) & 0xff);
        out[off + 4] = static_cast<std::uint8_t>((q24 >> 8)  & 0xff);
        out[off + 5] = static_cast<std::uint8_t>( q24        & 0xff);
    }
}

} // namespace AetherSDR::anan
