// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// DMR (ETSI TS 102 361-1) framing and forward error correction used by the
// host-side receiver: sync words, slot type Golay(20,8), EMB QR(16,7),
// BPTC(196,96) with Hamming rows/columns, RS(12,9) full link control, and the
// embedded link control spread over voice bursts B-E. Encoders are included so
// tests can build bursts the decoder has never seen.
//
// Bits are one per byte (0/1), most significant bit first, numbered as in a
// 264-bit burst: payload 0-107, sync/EMB 108-155, payload 156-263.

#include <array>
#include <cstddef>
#include <cstdint>

namespace AetherSDR::dmr {

constexpr int kBurstBits = 264;
constexpr int kBurstSymbols = 132;
constexpr int kCachSymbols = 12;
constexpr int kSlotSymbols = kBurstSymbols + kCachSymbols;   // 30 ms
constexpr int kSyncSymbols = 24;
constexpr int kSyncFirstSymbol = 54;                          // symbols 54-77

enum class SyncKind : std::uint8_t {
    BsVoice, BsData, MsVoice, MsData,
    DirectTs1Voice, DirectTs1Data, DirectTs2Voice, DirectTs2Data,
    Count
};

// 48-bit sync words, bit 47 sent first.
std::uint64_t syncWord(SyncKind kind);
bool syncIsVoice(SyncKind kind);
// Which direct-mode slot a sync names: 0 = TS1, 1 = TS2, -1 = not direct mode.
int syncDirectSlot(SyncKind kind);
bool syncFromRepeater(SyncKind kind);

enum DataType : std::uint8_t {
    DtPiHeader = 0,
    DtVoiceLcHeader = 1,
    DtTerminatorWithLc = 2,
    DtCsbk = 3,
    DtMbcHeader = 4,
    DtMbcContinuation = 5,
    DtDataHeader = 6,
    DtRate12Data = 7,
    DtRate34Data = 8,
    DtIdle = 9,
    DtRate1Data = 10,
};

constexpr std::uint8_t kVoiceLcHeaderMask = 0x96;
constexpr std::uint8_t kTerminatorLcMask = 0x99;

// ---- Golay(20,8): slot type (colour code << 4 | data type) -------------------
// Codeword: info in bits 19-12, then 11 parity bits, then even overall parity.
std::uint32_t golay2087Encode(std::uint8_t info);
// Nearest codeword. Returns the Hamming distance (0-3 corrected), or -1.
int golay2087Decode(std::uint32_t code20, std::uint8_t& info);

// ---- QR(16,7): EMB (colour code << 3 | PI << 2 | LCSS) -----------------------
std::uint16_t qr1676Encode(std::uint8_t info7);
int qr1676Decode(std::uint16_t code16, std::uint8_t& info7);   // distance or -1

// ---- Hamming codes (bit arrays, data first, parity last) ---------------------
void hamming15113Encode(std::uint8_t* d);
bool hamming15113Correct(std::uint8_t* d);   // false: uncorrectable
void hamming1393Encode(std::uint8_t* d);
bool hamming1393Correct(std::uint8_t* d);
void hamming16114Encode(std::uint8_t* d);
bool hamming16114Correct(std::uint8_t* d);

// ---- BPTC(196,96) ------------------------------------------------------------
// in196: the 196 payload bits of a data burst (burst bits 0-97 then 166-263).
// Returns false if any row or column still fails after correction.
bool bptc19696Decode(const std::uint8_t* in196, std::uint8_t* out96, int* corrected = nullptr);
void bptc19696Encode(const std::uint8_t* in96, std::uint8_t* out196);

// ---- Link control ------------------------------------------------------------
struct LinkControl {
    std::uint8_t flco{0};         // 0 group voice, 3 unit-to-unit voice
    std::uint8_t fid{0};
    std::uint8_t options{0};
    std::uint32_t dst{0};         // talkgroup or radio ID
    std::uint32_t src{0};         // radio ID
    bool protect{false};

    bool group() const { return flco == 0; }
    bool voice() const { return flco == 0 || flco == 3; }
    // Service options bit 6 (ETSI TS 102 361-2): privacy, i.e. encrypted.
    bool privacy() const { return (options & 0x40) != 0; }
    bool operator==(const LinkControl& o) const
    {
        return flco == o.flco && fid == o.fid && options == o.options
            && dst == o.dst && src == o.src && protect == o.protect;
    }
    bool operator!=(const LinkControl& o) const { return !(*this == o); }
};

void lcToBytes(const LinkControl& lc, std::uint8_t out[9]);
LinkControl lcFromBytes(const std::uint8_t in[9]);

// RS(12,9) over GF(256): parity of 9 data bytes (before the mask is applied).
void rs129Parity(const std::uint8_t data[9], std::uint8_t parity[3]);
// Checks 12 bytes against `mask` and fixes one bad byte if that makes it valid.
bool rs129CheckAndCorrect(std::uint8_t bytes[12], std::uint8_t mask);

// Full LC in a voice LC header / terminator burst payload (196 bits).
bool decodeFullLc(const std::uint8_t* in196, std::uint8_t mask, LinkControl& lc);
void encodeFullLc(const LinkControl& lc, std::uint8_t mask, std::uint8_t* out196);

// Embedded LC: 128 bits sent 32 at a time in voice bursts B, C, D, E.
void encodeEmbeddedLc(const LinkControl& lc, std::uint8_t out128[128]);
bool decodeEmbeddedLc(const std::uint8_t in128[128], LinkControl& lc);

// ---- Burst helpers -----------------------------------------------------------
// Bits 98-107 + 156-165 of a data burst.
std::uint32_t burstSlotTypeBits(const std::uint8_t* burst264);
void burstSetSlotType(std::uint8_t* burst264, std::uint32_t code20);
// Bits 108-115 + 148-155 of a voice burst without sync.
std::uint16_t burstEmbBits(const std::uint8_t* burst264);
void burstSetEmb(std::uint8_t* burst264, std::uint16_t code16);
void burstPayload196(const std::uint8_t* burst264, std::uint8_t* out196);
void burstSetPayload196(std::uint8_t* burst264, const std::uint8_t* in196);
void burstSetSync(std::uint8_t* burst264, SyncKind kind);
// Three 72-bit AMBE+2 frames of a voice burst, packed 9 bytes each.
void burstVoiceFrames(const std::uint8_t* burst264, std::uint8_t out[3][9]);
void burstSetVoiceFrames(std::uint8_t* burst264, const std::uint8_t in[3][9]);

// Dibit <-> 4FSK symbol (+3, +1, -1, -3).
int dibitToSymbol(std::uint8_t b0, std::uint8_t b1);
void symbolToDibit(int symbol, std::uint8_t& b0, std::uint8_t& b1);

} // namespace AetherSDR::dmr
