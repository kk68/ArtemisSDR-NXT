// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/dmr/DmrFec.h"

#include <bit>
#include <cstring>

namespace AetherSDR::dmr {

namespace {

constexpr std::uint64_t kSyncWords[] = {
    0x755FD7DF75F7ULL,   // BS sourced voice
    0xDFF57D75DF5DULL,   // BS sourced data
    0x7F7D5DD57DFDULL,   // MS sourced voice
    0xD5D7F77FD757ULL,   // MS sourced data
    0x5D577F7757FFULL,   // direct TS1 voice
    0xF7FDD5DDFD55ULL,   // direct TS1 data
    0x7DFFD5F55D5FULL,   // direct TS2 voice
    0xD7557F5FF7F5ULL,   // direct TS2 data
};

// QR(16,7,6) codewords for the 7-bit EMB value (ETSI TS 102 361-1 B.3.2).
constexpr std::uint16_t kQr1676[128] = {
    0x0000, 0x0273, 0x04E5, 0x0696, 0x09C9, 0x0BBA, 0x0D2C, 0x0F5F, 0x11E2, 0x1391, 0x1507, 0x1774,
    0x182B, 0x1A58, 0x1CCE, 0x1EBD, 0x21B7, 0x23C4, 0x2552, 0x2721, 0x287E, 0x2A0D, 0x2C9B, 0x2EE8,
    0x3055, 0x3226, 0x34B0, 0x36C3, 0x399C, 0x3BEF, 0x3D79, 0x3F0A, 0x411E, 0x436D, 0x45FB, 0x4788,
    0x48D7, 0x4AA4, 0x4C32, 0x4E41, 0x50FC, 0x528F, 0x5419, 0x566A, 0x5935, 0x5B46, 0x5DD0, 0x5FA3,
    0x60A9, 0x62DA, 0x644C, 0x663F, 0x6960, 0x6B13, 0x6D85, 0x6FF6, 0x714B, 0x7338, 0x75AE, 0x77DD,
    0x7882, 0x7AF1, 0x7C67, 0x7E14, 0x804F, 0x823C, 0x84AA, 0x86D9, 0x8986, 0x8BF5, 0x8D63, 0x8F10,
    0x91AD, 0x93DE, 0x9548, 0x973B, 0x9864, 0x9A17, 0x9C81, 0x9EF2, 0xA1F8, 0xA38B, 0xA51D, 0xA76E,
    0xA831, 0xAA42, 0xACD4, 0xAEA7, 0xB01A, 0xB269, 0xB4FF, 0xB68C, 0xB9D3, 0xBBA0, 0xBD36, 0xBF45,
    0xC151, 0xC322, 0xC5B4, 0xC7C7, 0xC898, 0xCAEB, 0xCC7D, 0xCE0E, 0xD0B3, 0xD2C0, 0xD456, 0xD625,
    0xD97A, 0xDB09, 0xDD9F, 0xDFEC, 0xE0E6, 0xE295, 0xE403, 0xE670, 0xE92F, 0xEB5C, 0xEDCA, 0xEFB9,
    0xF104, 0xF377, 0xF5E1, 0xF792, 0xF8CD, 0xFABE, 0xFC28, 0xFE5B,
};

// Golay(23,12) generator x^11+x^10+x^6+x^5+x^4+x^2+1, shortened to (19,8).
constexpr std::uint32_t kGolayGenerator = 0xC75;

struct Gf256 {
    std::uint8_t exp[512]{};
    std::uint8_t log[256]{};
    constexpr Gf256()
    {
        unsigned x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[i] = static_cast<std::uint8_t>(x);
            log[x] = static_cast<std::uint8_t>(i);
            x <<= 1;
            if (x & 0x100) x ^= 0x11D;
        }
        for (int i = 255; i < 512; ++i)
            exp[i] = exp[i - 255];
    }
    constexpr std::uint8_t mul(std::uint8_t a, std::uint8_t b) const
    {
        if (!a || !b) return 0;
        return exp[log[a] + log[b]];
    }
};
constexpr Gf256 kGf{};

// g(x) = (x+a)(x+a^2)(x+a^3) = x^3 + 14x^2 + 56x + 64
constexpr std::uint8_t kRsPoly[3] = {64, 56, 14};

int bitsToInt(const std::uint8_t* bits, int count)
{
    int v = 0;
    for (int i = 0; i < count; ++i)
        v = (v << 1) | (bits[i] & 1);
    return v;
}

void intToBits(std::uint32_t v, int count, std::uint8_t* bits)
{
    for (int i = 0; i < count; ++i)
        bits[i] = static_cast<std::uint8_t>((v >> (count - 1 - i)) & 1u);
}

void bitsToBytes(const std::uint8_t* bits, int bytes, std::uint8_t* out)
{
    for (int i = 0; i < bytes; ++i)
        out[i] = static_cast<std::uint8_t>(bitsToInt(bits + 8 * i, 8));
}

void bytesToBits(const std::uint8_t* in, int bytes, std::uint8_t* bits)
{
    for (int i = 0; i < bytes; ++i)
        intToBits(in[i], 8, bits + 8 * i);
}

// Generic single-error Hamming correction from a syndrome table.
bool correctBySyndrome(std::uint8_t* d, unsigned syndrome, const std::uint8_t* dataSyndromes,
                       int dataBits, int parityBits)
{
    if (syndrome == 0)
        return true;
    for (int p = 0; p < parityBits; ++p) {
        if (syndrome == (1u << p)) {
            d[dataBits + p] ^= 1u;
            return true;
        }
    }
    for (int i = 0; i < dataBits; ++i) {
        if (dataSyndromes[i] == syndrome) {
            d[i] ^= 1u;
            return true;
        }
    }
    return false;
}

unsigned syndrome15113(const std::uint8_t* d)
{
    const unsigned c0 = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    const unsigned c1 = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    const unsigned c2 = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    const unsigned c3 = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
    return (c0 ^ d[11]) | ((c1 ^ d[12]) << 1) | ((c2 ^ d[13]) << 2) | ((c3 ^ d[14]) << 3);
}

unsigned syndrome1393(const std::uint8_t* d)
{
    const unsigned c0 = d[0] ^ d[1] ^ d[3] ^ d[5] ^ d[6];
    const unsigned c1 = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7];
    const unsigned c2 = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    const unsigned c3 = d[0] ^ d[2] ^ d[4] ^ d[5] ^ d[8];
    return (c0 ^ d[9]) | ((c1 ^ d[10]) << 1) | ((c2 ^ d[11]) << 2) | ((c3 ^ d[12]) << 3);
}

unsigned syndrome16114(const std::uint8_t* d)
{
    const unsigned c0 = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    const unsigned c1 = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    const unsigned c2 = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    const unsigned c3 = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
    const unsigned c4 = d[0] ^ d[2] ^ d[5] ^ d[6] ^ d[8] ^ d[9] ^ d[10];
    return (c0 ^ d[11]) | ((c1 ^ d[12]) << 1) | ((c2 ^ d[13]) << 2) | ((c3 ^ d[14]) << 3)
        | ((c4 ^ d[15]) << 4);
}

constexpr std::uint8_t kSyn15113[11] = {0x09, 0x0B, 0x0F, 0x07, 0x0E, 0x05, 0x0A, 0x0D, 0x03, 0x06, 0x0C};
constexpr std::uint8_t kSyn1393[9] = {0x0F, 0x07, 0x0E, 0x05, 0x0A, 0x0D, 0x03, 0x06, 0x0C};
constexpr std::uint8_t kSyn16114[11] = {0x19, 0x0B, 0x1F, 0x07, 0x0E, 0x15, 0x1A, 0x0D, 0x13, 0x16, 0x1C};

// BPTC matrix: index 0 is R(3); row r occupies 1 + 15r .. 15 + 15r.
constexpr int kBptcRows = 13;
constexpr int kBptcCols = 15;
inline int bptcIndex(int row, int col) { return 1 + row * kBptcCols + col; }

void bptcDataPositions(int* out96)
{
    int n = 0;
    for (int col = 3; col < 11; ++col)           // row 0: after R(2..0)
        out96[n++] = bptcIndex(0, col);
    for (int row = 1; row < 9; ++row)
        for (int col = 0; col < 11; ++col)
            out96[n++] = bptcIndex(row, col);
}

// Embedded LC: 72 bits of LC placed in an 8 x 16 matrix, with the 5-bit
// checksum in column 10 of rows 2-6.
constexpr int kEmbDataRanges[7][2] = {{0, 11}, {16, 27}, {32, 42}, {48, 58}, {64, 74}, {80, 90}, {96, 106}};
constexpr int kEmbCrcPositions[5] = {42, 58, 74, 90, 106};   // bit 4 .. bit 0

std::uint8_t lcChecksum5(const std::uint8_t bytes[9])
{
    unsigned sum = 0;
    for (int i = 0; i < 9; ++i)
        sum += bytes[i];
    return static_cast<std::uint8_t>(sum % 31u);
}

} // namespace

std::uint64_t syncWord(SyncKind kind)
{
    return kSyncWords[static_cast<int>(kind)];
}

bool syncIsVoice(SyncKind kind)
{
    switch (kind) {
    case SyncKind::BsVoice:
    case SyncKind::MsVoice:
    case SyncKind::DirectTs1Voice:
    case SyncKind::DirectTs2Voice:
        return true;
    default:
        return false;
    }
}

int syncDirectSlot(SyncKind kind)
{
    switch (kind) {
    case SyncKind::DirectTs1Voice:
    case SyncKind::DirectTs1Data:
        return 0;
    case SyncKind::DirectTs2Voice:
    case SyncKind::DirectTs2Data:
        return 1;
    default:
        return -1;
    }
}

bool syncFromRepeater(SyncKind kind)
{
    return kind == SyncKind::BsVoice || kind == SyncKind::BsData;
}

// ---- Golay -------------------------------------------------------------------

std::uint32_t golay2087Encode(std::uint8_t info)
{
    std::uint32_t rem = static_cast<std::uint32_t>(info) << 11;
    for (int bit = 18; bit >= 11; --bit) {
        if (rem & (1u << bit))
            rem ^= kGolayGenerator << (bit - 11);
    }
    const std::uint32_t code19 = (static_cast<std::uint32_t>(info) << 11) | (rem & 0x7FF);
    const std::uint32_t parity = std::popcount(code19) & 1u;
    return (code19 << 1) | parity;
}

int golay2087Decode(std::uint32_t code20, std::uint8_t& info)
{
    int best = 99;
    int bestInfo = 0;
    for (int v = 0; v < 256; ++v) {
        const int d = std::popcount((golay2087Encode(static_cast<std::uint8_t>(v)) ^ code20) & 0xFFFFFu);
        if (d < best) {
            best = d;
            bestInfo = v;
            if (d == 0) break;
        }
    }
    if (best > 3)
        return -1;
    info = static_cast<std::uint8_t>(bestInfo);
    return best;
}

// ---- QR ----------------------------------------------------------------------

std::uint16_t qr1676Encode(std::uint8_t info7)
{
    return kQr1676[info7 & 0x7F];
}

int qr1676Decode(std::uint16_t code16, std::uint8_t& info7)
{
    int best = 99;
    int bestInfo = 0;
    for (int v = 0; v < 128; ++v) {
        const int d = std::popcount(static_cast<unsigned>(kQr1676[v] ^ code16));
        if (d < best) {
            best = d;
            bestInfo = v;
            if (d == 0) break;
        }
    }
    if (best > 2)
        return -1;
    info7 = static_cast<std::uint8_t>(bestInfo);
    return best;
}

// ---- Hamming -----------------------------------------------------------------

void hamming15113Encode(std::uint8_t* d)
{
    d[11] = d[12] = d[13] = d[14] = 0;
    const unsigned s = syndrome15113(d);
    d[11] = s & 1u; d[12] = (s >> 1) & 1u; d[13] = (s >> 2) & 1u; d[14] = (s >> 3) & 1u;
}

bool hamming15113Correct(std::uint8_t* d)
{
    return correctBySyndrome(d, syndrome15113(d), kSyn15113, 11, 4);
}

void hamming1393Encode(std::uint8_t* d)
{
    d[9] = d[10] = d[11] = d[12] = 0;
    const unsigned s = syndrome1393(d);
    d[9] = s & 1u; d[10] = (s >> 1) & 1u; d[11] = (s >> 2) & 1u; d[12] = (s >> 3) & 1u;
}

bool hamming1393Correct(std::uint8_t* d)
{
    return correctBySyndrome(d, syndrome1393(d), kSyn1393, 9, 4);
}

void hamming16114Encode(std::uint8_t* d)
{
    d[11] = d[12] = d[13] = d[14] = d[15] = 0;
    const unsigned s = syndrome16114(d);
    for (int p = 0; p < 5; ++p)
        d[11 + p] = (s >> p) & 1u;
}

bool hamming16114Correct(std::uint8_t* d)
{
    return correctBySyndrome(d, syndrome16114(d), kSyn16114, 11, 5);
}

// ---- BPTC(196,96) --------------------------------------------------------------

bool bptc19696Decode(const std::uint8_t* in196, std::uint8_t* out96, int* corrected)
{
    std::uint8_t m[196];
    for (int a = 0; a < 196; ++a)
        m[a] = in196[(a * 181) % 196] & 1u;

    int fixes = 0;
    for (int pass = 0; pass < 5; ++pass) {
        bool changed = false;
        for (int col = 0; col < kBptcCols; ++col) {
            std::uint8_t c[13];
            for (int row = 0; row < kBptcRows; ++row)
                c[row] = m[bptcIndex(row, col)];
            if (syndrome1393(c) != 0 && hamming1393Correct(c)) {
                for (int row = 0; row < kBptcRows; ++row) {
                    if (m[bptcIndex(row, col)] != c[row]) {
                        m[bptcIndex(row, col)] = c[row];
                        changed = true;
                        ++fixes;
                    }
                }
            }
        }
        for (int row = 0; row < 9; ++row) {
            std::uint8_t* r = &m[bptcIndex(row, 0)];
            if (syndrome15113(r) != 0 && hamming15113Correct(r)) {
                changed = true;
                ++fixes;
            }
        }
        if (!changed)
            break;
    }

    bool ok = true;
    for (int row = 0; row < 9 && ok; ++row)
        ok = syndrome15113(&m[bptcIndex(row, 0)]) == 0;
    for (int col = 0; col < kBptcCols && ok; ++col) {
        std::uint8_t c[13];
        for (int row = 0; row < kBptcRows; ++row)
            c[row] = m[bptcIndex(row, col)];
        ok = syndrome1393(c) == 0;
    }

    int pos[96];
    bptcDataPositions(pos);
    for (int i = 0; i < 96; ++i)
        out96[i] = m[pos[i]];
    if (corrected) *corrected = fixes;
    return ok;
}

void bptc19696Encode(const std::uint8_t* in96, std::uint8_t* out196)
{
    std::uint8_t m[196]{};
    int pos[96];
    bptcDataPositions(pos);
    for (int i = 0; i < 96; ++i)
        m[pos[i]] = in96[i] & 1u;
    for (int row = 0; row < 9; ++row)
        hamming15113Encode(&m[bptcIndex(row, 0)]);
    for (int col = 0; col < kBptcCols; ++col) {
        std::uint8_t c[13];
        for (int row = 0; row < kBptcRows; ++row)
            c[row] = m[bptcIndex(row, col)];
        hamming1393Encode(c);
        for (int row = 9; row < kBptcRows; ++row)
            m[bptcIndex(row, col)] = c[row];
    }
    for (int a = 0; a < 196; ++a)
        out196[(a * 181) % 196] = m[a];
}

// ---- Link control ------------------------------------------------------------

void lcToBytes(const LinkControl& lc, std::uint8_t out[9])
{
    out[0] = static_cast<std::uint8_t>((lc.protect ? 0x80 : 0) | (lc.flco & 0x3F));
    out[1] = lc.fid;
    out[2] = lc.options;
    out[3] = static_cast<std::uint8_t>(lc.dst >> 16);
    out[4] = static_cast<std::uint8_t>(lc.dst >> 8);
    out[5] = static_cast<std::uint8_t>(lc.dst);
    out[6] = static_cast<std::uint8_t>(lc.src >> 16);
    out[7] = static_cast<std::uint8_t>(lc.src >> 8);
    out[8] = static_cast<std::uint8_t>(lc.src);
}

LinkControl lcFromBytes(const std::uint8_t in[9])
{
    LinkControl lc;
    lc.protect = (in[0] & 0x80) != 0;
    lc.flco = in[0] & 0x3F;
    lc.fid = in[1];
    lc.options = in[2];
    lc.dst = (std::uint32_t(in[3]) << 16) | (std::uint32_t(in[4]) << 8) | in[5];
    lc.src = (std::uint32_t(in[6]) << 16) | (std::uint32_t(in[7]) << 8) | in[8];
    return lc;
}

void rs129Parity(const std::uint8_t data[9], std::uint8_t parity[3])
{
    std::uint8_t r[3]{};   // r[2] is the highest-order remainder term
    for (int i = 0; i < 9; ++i) {
        const std::uint8_t fb = data[i] ^ r[2];
        r[2] = r[1] ^ kGf.mul(kRsPoly[2], fb);
        r[1] = r[0] ^ kGf.mul(kRsPoly[1], fb);
        r[0] = kGf.mul(kRsPoly[0], fb);
    }
    parity[0] = r[2];
    parity[1] = r[1];
    parity[2] = r[0];
}

bool rs129CheckAndCorrect(std::uint8_t bytes[12], std::uint8_t mask)
{
    auto valid = [mask](const std::uint8_t* b) {
        std::uint8_t p[3];
        rs129Parity(b, p);
        return p[0] == (b[9] ^ mask) && p[1] == (b[10] ^ mask) && p[2] == (b[11] ^ mask);
    };
    if (valid(bytes))
        return true;
    // One bad byte: try every value at every position (12 x 255 trials).
    for (int pos = 0; pos < 12; ++pos) {
        const std::uint8_t keep = bytes[pos];
        for (int v = 0; v < 256; ++v) {
            if (v == keep) continue;
            bytes[pos] = static_cast<std::uint8_t>(v);
            if (valid(bytes))
                return true;
        }
        bytes[pos] = keep;
    }
    return false;
}

bool decodeFullLc(const std::uint8_t* in196, std::uint8_t mask, LinkControl& lc)
{
    std::uint8_t bits[96];
    bptc19696Decode(in196, bits);   // RS below is the real check
    std::uint8_t bytes[12];
    bitsToBytes(bits, 12, bytes);
    if (!rs129CheckAndCorrect(bytes, mask))
        return false;
    lc = lcFromBytes(bytes);
    return true;
}

void encodeFullLc(const LinkControl& lc, std::uint8_t mask, std::uint8_t* out196)
{
    std::uint8_t bytes[12];
    lcToBytes(lc, bytes);
    rs129Parity(bytes, bytes + 9);
    for (int i = 9; i < 12; ++i)
        bytes[i] ^= mask;
    std::uint8_t bits[96];
    bytesToBits(bytes, 12, bits);
    bptc19696Encode(bits, out196);
}

void encodeEmbeddedLc(const LinkControl& lc, std::uint8_t out128[128])
{
    std::uint8_t bytes[9];
    lcToBytes(lc, bytes);
    std::uint8_t lcBits[72];
    bytesToBits(bytes, 9, lcBits);
    const std::uint8_t crc = lcChecksum5(bytes);

    std::uint8_t m[128]{};
    int b = 0;
    for (const auto& range : kEmbDataRanges)
        for (int a = range[0]; a < range[1]; ++a)
            m[a] = lcBits[b++];
    for (int i = 0; i < 5; ++i)
        m[kEmbCrcPositions[i]] = (crc >> (4 - i)) & 1u;
    for (int row = 0; row < 7; ++row)
        hamming16114Encode(&m[row * 16]);
    for (int col = 0; col < 16; ++col) {
        std::uint8_t p = 0;
        for (int row = 0; row < 7; ++row)
            p ^= m[row * 16 + col];
        m[112 + col] = p;
    }
    // Sent down the columns.
    int idx = 0;
    for (int a = 0; a < 128; ++a) {
        out128[a] = m[idx];
        idx += 16;
        if (idx > 127) idx -= 127;
    }
}

bool decodeEmbeddedLc(const std::uint8_t in128[128], LinkControl& lc)
{
    std::uint8_t m[128];
    int idx = 0;
    for (int a = 0; a < 128; ++a) {
        m[idx] = in128[a] & 1u;
        idx += 16;
        if (idx > 127) idx -= 127;
    }
    for (int row = 0; row < 7; ++row) {
        if (!hamming16114Correct(&m[row * 16]))
            return false;
    }
    for (int col = 0; col < 16; ++col) {
        std::uint8_t p = 0;
        for (int row = 0; row < 8; ++row)
            p ^= m[row * 16 + col];
        if (p)
            return false;
    }
    std::uint8_t lcBits[72];
    int b = 0;
    for (const auto& range : kEmbDataRanges)
        for (int a = range[0]; a < range[1]; ++a)
            lcBits[b++] = m[a];
    std::uint8_t crc = 0;
    for (int i = 0; i < 5; ++i)
        crc = static_cast<std::uint8_t>((crc << 1) | m[kEmbCrcPositions[i]]);
    std::uint8_t bytes[9];
    bitsToBytes(lcBits, 9, bytes);
    if (lcChecksum5(bytes) != crc)
        return false;
    lc = lcFromBytes(bytes);
    return true;
}

// ---- Burst helpers -----------------------------------------------------------

std::uint32_t burstSlotTypeBits(const std::uint8_t* burst)
{
    std::uint32_t v = 0;
    for (int i = 98; i < 108; ++i) v = (v << 1) | (burst[i] & 1u);
    for (int i = 156; i < 166; ++i) v = (v << 1) | (burst[i] & 1u);
    return v;
}

void burstSetSlotType(std::uint8_t* burst, std::uint32_t code20)
{
    std::uint8_t bits[20];
    intToBits(code20, 20, bits);
    std::memcpy(burst + 98, bits, 10);
    std::memcpy(burst + 156, bits + 10, 10);
}

std::uint16_t burstEmbBits(const std::uint8_t* burst)
{
    std::uint32_t v = 0;
    for (int i = 108; i < 116; ++i) v = (v << 1) | (burst[i] & 1u);
    for (int i = 148; i < 156; ++i) v = (v << 1) | (burst[i] & 1u);
    return static_cast<std::uint16_t>(v);
}

void burstSetEmb(std::uint8_t* burst, std::uint16_t code16)
{
    std::uint8_t bits[16];
    intToBits(code16, 16, bits);
    std::memcpy(burst + 108, bits, 8);
    std::memcpy(burst + 148, bits + 8, 8);
}

void burstPayload196(const std::uint8_t* burst, std::uint8_t* out196)
{
    std::memcpy(out196, burst, 98);
    std::memcpy(out196 + 98, burst + 166, 98);
}

void burstSetPayload196(std::uint8_t* burst, const std::uint8_t* in196)
{
    std::memcpy(burst, in196, 98);
    std::memcpy(burst + 166, in196 + 98, 98);
}

void burstSetSync(std::uint8_t* burst, SyncKind kind)
{
    intToBits(static_cast<std::uint32_t>(syncWord(kind) >> 24), 24, burst + 108);
    intToBits(static_cast<std::uint32_t>(syncWord(kind) & 0xFFFFFF), 24, burst + 132);
}

void burstVoiceFrames(const std::uint8_t* burst, std::uint8_t out[3][9])
{
    std::uint8_t bits[216];
    std::memcpy(bits, burst, 108);
    std::memcpy(bits + 108, burst + 156, 108);
    for (int f = 0; f < 3; ++f)
        bitsToBytes(bits + 72 * f, 9, out[f]);
}

void burstSetVoiceFrames(std::uint8_t* burst, const std::uint8_t in[3][9])
{
    std::uint8_t bits[216];
    for (int f = 0; f < 3; ++f)
        bytesToBits(in[f], 9, bits + 72 * f);
    std::memcpy(burst, bits, 108);
    std::memcpy(burst + 156, bits + 108, 108);
}

int dibitToSymbol(std::uint8_t b0, std::uint8_t b1)
{
    // 01 -> +3, 00 -> +1, 10 -> -1, 11 -> -3
    if (!b0) return b1 ? 3 : 1;
    return b1 ? -3 : -1;
}

void symbolToDibit(int symbol, std::uint8_t& b0, std::uint8_t& b1)
{
    switch (symbol) {
    case 3:  b0 = 0; b1 = 1; break;
    case 1:  b0 = 0; b1 = 0; break;
    case -1: b0 = 1; b1 = 0; break;
    default: b0 = 1; b1 = 1; break;
    }
}

} // namespace AetherSDR::dmr
