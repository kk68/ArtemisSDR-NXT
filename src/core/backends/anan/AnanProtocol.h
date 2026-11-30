// =================================================================
// src/core/backends/anan/AnanProtocol.h  (AetherSunSDR)
// =================================================================
//
// openHPSDR Protocol 2 wire codec for the Orion MkII board family
// (ANAN-7000DLE / 7000DLE MkII / 8000DLE). Pure functions over byte
// arrays: no sockets, no Qt, no state. The connection layer stamps the
// per-port sequence numbers and owns timing.
//
// Ported from NereusSDR (https://github.com/boydsoftprez/NereusSDR,
// GPL-3.0) sources, which are themselves ports of Thetis
// (https://github.com/ramdor/Thetis, GPL-2.0-or-later):
//   src/core/codec/P2CodecOrionMkII.{h,cpp}   (packet composers, Alex
//     builders, PureSignal/diversity DDC assignment)
//     <- Thetis Project Files/Source/ChannelMaster/network.c:821-1248
//        and Console/console.cs:8211-8303 [v2.10.3.13..15]
//   src/core/codec/AlexFilterMap.{h,cpp}      (frequency -> Alex bits)
//     <- Thetis Console/console.cs:6830-6942, 6953-7067, 7168-7234,
//        15487-15510 [v2.10.3.15]
//   src/core/P2RadioConnection.cpp            (DDC IQ decode, status
//     decode, mic decode, TX IQ frame)
//     <- Thetis ChannelMaster/network.c:509-806 [v2.10.3.13]
// The original licence headers of those Thetis sources are included
// verbatim below, as NereusSDR's docs/attribution/HOW-TO-PORT.md
// requires of every port.
//
// Cross-checked against the TAPR Orion MkII Protocol 2 gateware
// (GPL-3.0, Orion2_P2_v2.2.10: High_Priority_CC.v, General_CC.v,
// Rx_specific_C&C.v, Tx_specific_C&C.v, Ethernet/sdr_send.v) and the
// openHPSDR Ethernet Protocol v4.4 specification; see
// docs/anan/PROTOCOL_LEDGER.md for the per-fact provenance.
//
// =================================================================
// Modification history (AetherSunSDR):
//   2026-09-11 — Ported to AetherSunSDR's src/core/backends/anan/ by
//                Kosta Kanchev (KK68), with AI-assisted transformation
//                via Anthropic Claude Code. Renamed into the AetherSDR
//                namespace, reduced to the Orion MkII family, Qt types
//                replaced by <cstdint>/<array>/<span>, CodecContext
//                fields renamed as noted inline. Byte layouts unchanged.
// =================================================================
// Modification history (NereusSDR):
//   2026-04-20 — Reimplemented in C++20/Qt6 for NereusSDR by J.J. Boyd
//                (KG4VCF), with AI-assisted transformation via Anthropic
//                Claude Code.
//   2026-05-17 — PureSignal DDC config per-board dispatch (issue #263).
//   2026-05-23 — ANAN-G2E bench fixes to Alex1 (bits 27/18/8/12).
//   2026-07-25 — computeBpf1 / computeRxPreselector (MkII band-pass
//                bank); issue #257 MkII relay split in buildAlex0.
// =================================================================
//
// === Verbatim Thetis ChannelMaster/network.c header ===
//
// /*
//  * network.c
//  * Copyright (C) 2015-2020 Doug Wigley (W5WC)
//  *
//  * This library is free software; you can redistribute it and/or
//  * modify it under the terms of the GNU Lesser General Public
//  * License as published by the Free Software Foundation; either
//  * version 2 of the License, or (at your option) any later version.
//  *
//  * This library is distributed in the hope that it will be useful,
//  * but WITHOUT ANY WARRANTY; without even the implied warranty of
//  * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
//  * Lesser General Public License for more details.
//  *
//  * You should have received a copy of the GNU Lesser General Public
//  * License along with this library; if not, write to the Free Software
//  * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
//  *
//  */
//
// === Verbatim Thetis Console/console.cs header (lines 1-50) ===
//
// //=================================================================
// // console.cs
// //=================================================================
// // Thetis is a C# implementation of a Software Defined Radio.
// // Copyright (C) 2004-2009  FlexRadio Systems
// // Copyright (C) 2010-2020  Doug Wigley
// // Credit is given to Sizenko Alexander of Style-7 (http://www.styleseven.com/) for the Digital-7 font.
// //
// // This program is free software; you can redistribute it and/or
// // modify it under the terms of the GNU General Public License
// // as published by the Free Software Foundation; either version 2
// // of the License, or (at your option) any later version.
// //
// // This program is distributed in the hope that it will be useful,
// // but WITHOUT ANY WARRANTY; without even the implied warranty of
// // MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// // GNU General Public License for more details.
// //
// // You should have received a copy of the GNU General Public License
// // along with this program; if not, write to the Free Software
// // Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
// //
// // You may contact us via email at: sales@flex-radio.com.
// // Paper mail may be sent to:
// //    FlexRadio Systems
// //    8900 Marybank Dr.
// //    Austin, TX 78750
// //    USA
// //
// //=================================================================
// // Modifications to support the Behringer Midi controllers
// // by Chris Codella, W2PA, May 2017.  Indicated by //-W2PA comment lines.
// // Modifications for using the new database import function.  W2PA, 29 May 2017
// // Support QSK, possible with Protocol-2 firmware v1.7 (Orion-MkI and Orion-MkII), and later.  W2PA, 5 April 2019
// // Modfied heavily - Copyright (C) 2019-2026 Richard Samphire (MW0LGE)
// //
// //============================================================================================//
// // Dual-Licensing Statement (Applies Only to Author's Contributions, Richard Samphire MW0LGE) //
// // ------------------------------------------------------------------------------------------ //
// // For any code originally written by Richard Samphire MW0LGE, or for any modifications       //
// // made by him, the copyright holder for those portions (Richard Samphire) reserves the       //
// // right to use, license, and distribute such code under different terms, including           //
// // closed-source and proprietary licences, in addition to the GNU General Public License      //
// // granted above. Nothing in this statement restricts any rights granted to recipients under  //
// // the GNU GPL. Code contributed by others (not Richard Samphire) remains licensed under      //
// // its original terms and is not affected by this dual-licensing statement in any way.        //
// // Richard Samphire can be reached by email at :  mw0lge@grange-lane.co.uk                    //
// //============================================================================================//
// //
// // Migrated to VS2026 - 18/12/25 MW0LGE v2.10.3.12
// =================================================================

#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace AetherSDR::anan {

// ── Wire constants ──────────────────────────────────────────────────────────
// Ports are the protocol defaults (General_CC.v:104-126 falls back to them
// when the general packet carries zero). Radio->host streams are told apart
// by SOURCE port: portIndex = sourcePort - kPortBase.
inline constexpr std::uint16_t kDiscoveryPort   = 1024;   // general/command
inline constexpr int           kPortBase        = 1025;
inline constexpr int           kPortRxSpecific  = 1025;   // host -> radio
inline constexpr int           kPortTxSpecific  = 1026;   // host -> radio
inline constexpr int           kPortHighPriority= 1027;   // host -> radio
inline constexpr int           kPortRxAudio     = 1028;   // host -> radio
inline constexpr int           kPortDucIq       = 1029;   // host -> radio
inline constexpr int           kPortStatus      = 1025;   // radio -> host
inline constexpr int           kPortMic         = 1026;   // radio -> host
inline constexpr int           kPortWidebandBase= 1027;   // radio -> host, + adc
inline constexpr int           kPortDdcIqBase   = 1035;   // radio -> host, + ddc

inline constexpr std::size_t kGeneralPacketSize      = 60;
inline constexpr std::size_t kHighPriorityPacketSize = 1444;
inline constexpr std::size_t kRxSpecificPacketSize   = 1444;
inline constexpr std::size_t kTxSpecificPacketSize   = 60;
inline constexpr std::size_t kDdcIqPacketSize        = 1444;
inline constexpr std::size_t kDucIqPacketSize        = 1444;
inline constexpr std::size_t kMicPacketSize          = 132;
inline constexpr std::size_t kStatusPacketSize       = 60;
inline constexpr std::size_t kDiscoveryPacketSize    = 60;

inline constexpr int kDdcSamplesPerPacket = 238;   // sdr_send.v:331-390
inline constexpr int kDucSamplesPerPacket = 240;   // byte_to_48bits.v
inline constexpr int kMicSamplesPerPacket = 64;    // sdr_send.v:394-397
// Thetis composes seven DDC slots (network.c:936-1005); the Orion MkII
// gateware has eight (Orion.v:825 NR = 8) but DDC7 is never addressed.
inline constexpr int kMaxDdc = 7;
inline constexpr int kPrimaryRxDdc = 2;            // DDC0/1 are the PS pair
inline constexpr double kMasterClockHz = 122'880'000.0;   // Orion.v:826
inline constexpr std::uint8_t kBoardOrionMkII = 0x05;     // Orion.v:831

// ── Discovery ───────────────────────────────────────────────────────────────
// 60 zero bytes with [4] = 0x02, to port 1024 (sdr_receive.v:80-107).
std::array<std::uint8_t, kDiscoveryPacketSize> discoveryRequest() noexcept;

// "Set IP address" on the programming port (sdr_receive.v ST_SETIP, Orion MkII
// / Anvelina / Odyssey gateware alike): 60 bytes to port 1024, [4] = 0x03,
// [5..10] the radio's MAC (the gateware ignores a frame for another MAC),
// [11..14] the IPv4 address big-endian. The gateware only accepts it as a
// BROADCAST, writes the address to EEPROM and resets the FPGA; 0.0.0.0
// (or FF.FF.FF.FF) means "no static address": DHCP, then APIPA
// (network.v static_ip_assigned). No reply is sent.
std::array<std::uint8_t, kDiscoveryPacketSize> setIpRequest(
    const std::array<std::uint8_t, 6>& mac, std::uint32_t ipv4) noexcept;

struct DiscoveryReply {
    std::uint8_t status{0};            // 0x02 idle, 0x03 already running
    std::array<std::uint8_t, 6> mac{};
    std::uint8_t boardType{0};         // 0x05 = Orion MkII
    std::uint8_t protocolVersion{0};   // 44 = spec v4.4
    std::uint8_t codeVersion{0};       // 22 = FW 2.2
    std::uint8_t ddcCount{0};
    std::uint8_t betaVersion{0};       // 3 = FW 2.2.3
    [[nodiscard]] bool isRunning() const noexcept { return status == 0x03; }
    [[nodiscard]] bool isOrionMkII() const noexcept { return boardType == kBoardOrionMkII; }
};
// sdr_send.v:177-181: {0,0,0,0, 2+run, MAC[6], board, protocol, code,
// 0*6, number_Rx, 1, 0, beta}.
std::optional<DiscoveryReply> parseDiscoveryReply(
    std::span<const std::uint8_t> packet) noexcept;

// ── Command state (NereusSDR CodecContext, reduced to this board) ───────────
// One snapshot of everything the four command packets read. Kept as a plain
// aggregate so every composer is a pure function of {state} and the tests
// need no socket. Field names map to NereusSDR's CodecContext as commented.
struct CommandState {
    // General packet
    int  portBase{kPortBase};               // p2CustomPortBase
    bool watchdog{true};                    // p2Wdt — MUST stay armed while streaming
    bool paEnabled{false};                  // !p2TxPa; general byte 58 bit 0
    std::uint8_t widebandEnableMask{0};     // p2WbEnableMask
    int  wbSamplesPerPacket{512};
    int  wbSampleSize{16};
    int  wbUpdateRate{70};
    int  wbPacketsPerFrame{32};

    // High-priority packet
    bool running{false};                    // p2Running — the run bit
    bool ptt{false};                        // p2PttOut
    bool cwx{false};                        // p2Cwx
    bool dot{false};                        // p2Dot
    bool dash{false};                       // p2Dash
    std::array<std::uint64_t, kMaxDdc> rxFreqHz{};
    std::uint64_t txFreqHz{0};
    double freqCorrectionFactor{1.0};       // Thetis FreqCorrectionFactor
    bool pureSignalRun{false};              // puresignalRun
    int  psFeedbackAttDb{31};               // ADC0 step attenuation while keyed with PureSignal
    int  driveLevel{0};                     // p2DriveLevel 0..255
    bool rx1Preamp{false};                  // p2Rx1Preamp (byte 1403 bit 1)
    std::array<bool, 3> rxPreamp{};         // rxPreamp[0] (byte 1403 bit 0)
    std::array<int, 3>  rxStepAttn{};       // 0..31 dB, [1] -> byte 1442, [0] -> 1443

    // Alex (48-bit word split as Alex0 @1432, Alex1 @1428)
    int  rxAntenna{1};                      // p2AlexRxAnt: 1..3
    int  txAntenna{1};                      // p2AlexTxAnt: 1..3
    int  rxOnlyAntenna{0};                  // rxOnlyAnt: 0 none, 1 EXT2, 2 EXT1, 3 XVTR
    bool rxOut{false};                      // rxOut (RX bypass / master-in relay)
    bool mox{false};                        // mox: keyed
    bool mkiiBpf{true};                     // this board carries the MkII BPF bank
    std::uint8_t hpfBits{0};                // alexHpfBits (ADC0 preselector)
    int  hpfBitsAdc1{-1};                   // alexHpfBitsAdc1, -1 = mirror ADC0
    std::uint8_t lpfBitsRx{0};              // alexLpfBits (Alex0 while receiving)
    std::uint8_t lpfBitsTx{0};              // alexLpfBitsTx (Alex1, and Alex0 while keyed)

    // DDC-specific packet
    int  numAdc{2};                         // p2NumAdc
    std::array<bool, 3> dither{true, true, true};
    std::array<bool, 3> random{true, true, true};
    std::array<bool, kMaxDdc> ddcEnable{};  // p2RxEnable
    std::array<int, kMaxDdc>  ddcAdc{};     // p2RxAdcAssign
    std::array<int, kMaxDdc>  ddcRateKhz{48, 48, 48, 48, 48, 48, 48};
    std::array<int, kMaxDdc>  ddcBitDepth{24, 24, 24, 24, 24, 24, 24};
    std::uint8_t ddcSync{0};                // p2RxSync -> byte 1363
    std::uint16_t adcCtrl{0};               // adcCtrl: rx_adc_ctrl1 | rx_adc_ctrl2 << 8
    bool diversity{false};

    // DUC-specific packet
    int  numDac{1};
    std::uint8_t cwModeControl{0};          // p2CwModeControl (byte 5 bits)
    int  cwSidetoneLevel{0};
    int  cwSidetoneFreq{0};
    int  cwKeyerSpeed{0};
    int  cwKeyerWeight{0};
    int  cwHangDelay{0};
    int  cwRfDelay{0};
    int  cwEdgeLength{7};                   // Thetis create_rnet:1454
    int  txSamplingRateKhz{192};
    int  txPhaseShift{0};
    std::uint8_t micControl{0};             // p2MicControl (byte 50)
    int  micLineInGain{0};
    std::array<int, 3> txStepAttn{};        // [2]->57, [1]->58, [0]->59
};

// ── Composers (sequence bytes 0..3 are left zero for the caller) ────────────
void composeGeneral     (const CommandState& s, std::array<std::uint8_t, kGeneralPacketSize>& buf) noexcept;
void composeHighPriority(const CommandState& s, std::array<std::uint8_t, kHighPriorityPacketSize>& buf) noexcept;
void composeRxSpecific  (const CommandState& s, std::array<std::uint8_t, kRxSpecificPacketSize>& buf) noexcept;
void composeTxSpecific  (const CommandState& s, std::array<std::uint8_t, kTxSpecificPacketSize>& buf) noexcept;

// NCO phase word: Hz * 2^32 / 122.88 MHz, with Thetis' FreqCorrectionFactor
// folded in (factor 1.0 is the raw formula). network.c:936-1005.
std::uint32_t hzToPhaseWord(std::uint64_t hz, double factor) noexcept;

// The two 32-bit Alex registers, exposed for tests and the connection layer.
std::uint32_t buildAlex0(const CommandState& s) noexcept;   // bytes 1432-1435
std::uint32_t buildAlex1(const CommandState& s) noexcept;   // bytes 1428-1431

// Stamp a big-endian sequence number into bytes 0..3 of any command/stream
// packet.
void stampSequence(std::uint8_t* packet, std::uint32_t sequence) noexcept;

// ── Alex filter map (NereusSDR codec::alex) ─────────────────────────────────
namespace alex {
// Legacy ANAN-100/200 high-pass ladder. console.cs:6830-6942.
std::uint8_t computeHpf(double freqMhz) noexcept;
// MkII band-pass bank on the SAME relay bits. console.cs:6953-7067.
// THIS is the receive preselector for the 7000DLE.
std::uint8_t computeBpf1(double freqMhz) noexcept;
// Transmit low-pass; board independent. console.cs:7168-7234.
std::uint8_t computeLpf(double freqMhz) noexcept;
// Which receive frequency picks the shared low-pass when two receivers
// listen: the HIGHER one. console.cs:15487-15498.
double receiveLpfFrequencyMhz(double rx1Mhz, double rx2Mhz,
                              bool rx2Live, bool rx2PreampPresent) noexcept;
} // namespace alex

// ── DDC assignment (Thetis UpdateDDCs G2-class branch) ──────────────────────
struct SliceConfig {
    std::int64_t frequencyHz{0};
    int  sampleRateHz{192000};
    int  antennaIndex{1};        // ANT1=1, ANT2=2, ANT3=3, EXT1=4, EXT2=5, BYPS=6
    bool live{false};
};

// Diversity combiner (pihpsdr receiver.c rx_add_div_iq_samples): the
// reference stream plus the other stream scaled and rotated,
//   out = ref + (cos*I - sin*Q, sin*I + cos*Q) with cos/sin = 10^(dB/20) * e^(j phase).
// Interleaved I,Q floats in; `pairs` complex samples out.
void combineDiversity(const float* reference, const float* other, int pairs,
                      float cosGain, float sinGain, std::complex<float>* out) noexcept;

struct DdcAssignment {
    int ddcEnable{0};            // bit n = DDC n streams
    int syncEnable{0};           // bit n = DDC n folded into DDC0's packets
    int adcCtrl1{0};             // DDC0..3 ADC select, 2 bits each
    int adcCtrl2{0};             // DDC4..7
    int nDdc{0};
    int psFwdDdc{-1};
    int psRevDdc{-1};
    std::array<int, 8> rate{};   // Hz per DDC
    std::array<int, 5> streamDdc{-1, -1, -1, -1, -1};
};

// Stream i -> DDC 2+i; EXT1/EXT2 land on ADC1; PureSignal (while keyed)
// and diversity move stream 0 onto the DDC0/DDC1 synchronized pair.
// console.cs:8220-8303 [v2.10.3.15] via NereusSDR applyDdcAssignment.
DdcAssignment assignDdcs(const CommandState& s,
                         const std::array<SliceConfig, 5>& slices) noexcept;

// Load an assignment into the DDC-specific fields of a CommandState.
void applyAssignment(CommandState& s, const DdcAssignment& a) noexcept;

// ── Stream decoders / encoders ──────────────────────────────────────────────
struct DdcIqPacket {
    std::uint32_t sequence{0};
    int samples{0};                               // 238
    std::array<float, kDdcSamplesPerPacket * 2> iq{};   // I,Q interleaved, ±1.0
};
// 16-byte header then 238 x (I int24 BE, Q int24 BE). network.c:509-806.
bool decodeDdcIqPacket(std::span<const std::uint8_t> packet, DdcIqPacket& out) noexcept;

// When DDC0 carries synchronized streams, its packet interleaves them
// sample by sample: s0,s1,..,s(n-1),s0,... . Split into per-stream buffers
// of samples/n pairs each. router.c:91-103.
void deinterleaveSyncStreams(const DdcIqPacket& packet, int streams,
                             std::span<float> out) noexcept;

struct HighPriorityStatus {
    std::uint32_t sequence{0};
    bool ptt{false};
    bool dot{false};
    bool dash{false};
    std::uint8_t adcOverload{0};      // bit n = ADC n
    std::uint16_t exciterPower{0};    // bytes 2-3 after the header
    std::uint16_t forwardPower{0};    // bytes 10-11
    std::uint16_t reversePower{0};    // bytes 18-19
    std::uint16_t supplyVolts{0};     // bytes 45-46
    std::uint16_t userAdc1{0};        // bytes 51-52
    std::uint16_t userAdc0{0};        // bytes 53-54
};
// 60 bytes from source port 1025. network.c:686-748.
std::optional<HighPriorityStatus> decodeStatusPacket(
    std::span<const std::uint8_t> packet) noexcept;

// 132 bytes from source port 1026: seq + 64 x int16 BE at 48 kHz.
bool decodeMicPacket(std::span<const std::uint8_t> packet, std::uint32_t& sequence,
                     std::array<float, kMicSamplesPerPacket>& samples) noexcept;

// 4-byte seq + 240 x (I int24 BE, Q int24 BE), full scale ±8388607.
// Fewer than 240 pairs are zero-padded. deskhpsdr new_protocol.c:2795-2816
// via NereusSDR txIqFrameForTest.
void encodeDucIqPacket(std::uint32_t sequence, std::span<const float> iqPairs,
                       std::array<std::uint8_t, kDucIqPacketSize>& out) noexcept;

} // namespace AetherSDR::anan
