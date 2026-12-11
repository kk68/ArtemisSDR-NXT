// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Yaesu System Fusion (C4FM) air-interface coding: frame layout, FICH
// (Golay(24,12) + K=5 rate-1/2 convolutional code + dibit interleave + CRC),
// the data channels that carry callsigns, and the V/D mode 2 ("DN") voice
// channel down to the 49 AMBE+2 parameter bits. Layout and constants as in
// MMDVMHost (G4KLX, GPL-2.0-or-later); this implementation is independent.
//
// A frame is 120 bytes (960 bits, 480 4FSK symbols, 100 ms), bits MSB first:
//   bytes 0-4    frame sync D4 71 C9 63 4D
//   bytes 5-29   FICH (200 coded bits)
//   bytes 30-119 payload: 5 blocks of 18 bytes (144 bits)
// Dibit -> symbol: 01 = +3, 00 = +1, 10 = -1, 11 = -3 (as DMR).

#include <cstdint>
#include <string>

namespace AetherSDR::ysf {

constexpr int kFrameBytes = 120;
constexpr int kFrameBits = 960;
constexpr int kFrameSymbols = 480;
constexpr int kSyncSymbols = 20;
constexpr std::uint64_t kSyncWord = 0xD471C9634DULL;   // 40 bits
constexpr int kPayloadByte = 30;
constexpr int kCallsignLength = 10;

enum FrameType { FiHeader = 0, FiCommunications = 1, FiTerminator = 2, FiTest = 3 };
enum DataType { DtVdMode1 = 0, DtDataFr = 1, DtVdMode2 = 2, DtVoiceFr = 3 };
enum CallMode { CmGroup1 = 0, CmGroup2 = 1, CmIndividual = 3 };

struct Fich {
    int fi{0};        // FrameType
    int cs{0};        // callsign sequence
    int cm{0};        // CallMode
    int bn{0};        // block number
    int bt{0};        // block total
    int fn{0};        // frame number in the superframe
    int ft{0};        // frame total
    int dt{0};        // DataType
    int mr{0};        // 0 direct, 1 repeater not busy, 2 busy
    bool voip{false};
    bool dev{false};
    int dgid{0};      // digital group ID, 0-127
};

// ---- Primitives (exposed for tests) ---------------------------------------------
std::uint32_t golay24Encode(std::uint32_t data12);
// Corrects up to 3 bit errors. Returns errors corrected, or -1.
int golay24Decode(std::uint32_t code24, std::uint32_t& data12);
// CRC-16/CCITT (poly 0x1021, init 0, inverted), big-endian in the last 2 bytes.
bool crc16Check(const std::uint8_t* bytes, int length);
void crc16Add(std::uint8_t* bytes, int length);
// K=5 rate-1/2 code, g1 = 1 + D^3 + D^4, g2 = 1 + D + D^2 + D^4. nBits includes
// the 4 zero tail bits; out receives 2 * nBits bits.
void convEncode(const std::uint8_t* in, std::uint8_t* out, int nBits);
// Hard-decision Viterbi over nPairs code bit pairs; writes nPairs - 4 data bits.
// Returns the path metric (bit errors on the best path).
int viterbiDecode(const std::uint8_t* pairs, int nPairs, std::uint8_t* out);

inline bool bitAt(const std::uint8_t* p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1u; }
inline void setBit(std::uint8_t* p, int i, bool b)
{
    const auto mask = static_cast<std::uint8_t>(0x80u >> (i & 7));
    p[i >> 3] = b ? static_cast<std::uint8_t>(p[i >> 3] | mask)
                  : static_cast<std::uint8_t>(p[i >> 3] & ~mask);
}

// ---- Frame fields ------------------------------------------------------------------
bool decodeFich(const std::uint8_t frame[kFrameBytes], Fich& fich);
void encodeFich(const Fich& fich, std::uint8_t frame[kFrameBytes]);

// Header/terminator and V/D mode 1 data channel: half 0 = the first 9 bytes
// of each payload block, half 1 = the second 9. 20 bytes out (dewhitened):
// header half 0 = destination + source, half 1 = downlink + uplink.
bool decodeDataChannel(const std::uint8_t frame[kFrameBytes], int half, std::uint8_t out[20]);
void encodeDataChannel(const std::uint8_t in[20], int half, std::uint8_t frame[kFrameBytes]);

// V/D mode 2 data channel (the first 5 bytes of each block), 10 bytes out:
// FN 0 destination, 1 source, 2 downlink, 3 uplink, then remarks and data.
bool decodeVd2Data(const std::uint8_t frame[kFrameBytes], std::uint8_t out[10]);
void encodeVd2Data(const std::uint8_t in[10], std::uint8_t frame[kFrameBytes]);

// V/D mode 2 voice channel of payload block 0-4: the 49 AMBE+2 parameter bits
// (C0 12, C1 12, C2+C3 25), packed MSB first into 7 bytes. Returns the number
// of repeated-bit triplets that disagreed (0 = clean).
int decodeVd2Voice(const std::uint8_t frame[kFrameBytes], int block, std::uint8_t ambe49[7]);
void encodeVd2Voice(const std::uint8_t ambe49[7], int block, std::uint8_t frame[kFrameBytes]);

void writeSync(std::uint8_t frame[kFrameBytes]);

// Callsign field as text: printable ASCII, trailing spaces removed.
std::string callsignText(const std::uint8_t* field, int length = kCallsignLength);

} // namespace AetherSDR::ysf
