// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ysf/YsfFec.h"

#include <array>
#include <bit>
#include <cstring>
#include <vector>

namespace AetherSDR::ysf {

namespace {

constexpr std::uint32_t kGolayGenerator = 0xC75;   // x^11 + x^10 + x^6 + x^5 + x^4 + x^2 + 1

constexpr std::uint8_t kWhitening[20] = {0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                                         0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8};

// Dibit interleavers: code bit pair i sits at bit index(i), index(i)+1.
int interleave5x20(int i) { return (i % 5) * 40 + (i / 5) * 2; }
int interleave9x20(int i) { return (i % 9) * 40 + (i / 9) * 2; }
// Voice channel interleaver works on single bits.
int interleave26x4(int i) { return (i % 26) * 4 + i / 26; }

std::uint32_t golayRemainder(std::uint32_t word23)
{
    for (int i = 22; i >= 11; --i) {
        if (word23 & (1u << i))
            word23 ^= kGolayGenerator << (i - 11);
    }
    return word23 & 0x7FFu;
}

// Golay(23,12) is perfect: each of the 2048 syndromes is one error pattern of
// weight 0-3.
const std::array<std::uint32_t, 2048>& golaySyndromes()
{
    static const std::array<std::uint32_t, 2048> table = [] {
        std::array<std::uint32_t, 2048> t{};
        for (int a = 0; a < 23; ++a) {
            for (int b = a + 1; b < 23; ++b) {
                for (int c = b + 1; c < 23; ++c) {
                    const std::uint32_t e = (1u << a) | (1u << b) | (1u << c);
                    t[golayRemainder(e)] = e;
                }
                const std::uint32_t e = (1u << a) | (1u << b);
                t[golayRemainder(e)] = e;
            }
            t[golayRemainder(1u << a)] = 1u << a;
        }
        t[0] = 0;
        return t;
    }();
    return table;
}

std::uint16_t crc16(const std::uint8_t* bytes, int length)
{
    std::uint16_t crc = 0;
    for (int i = 0; i < length; ++i) {
        crc ^= static_cast<std::uint16_t>(bytes[i] << 8);
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000u) ? static_cast<std::uint16_t>((crc << 1) ^ 0x1021u)
                                  : static_cast<std::uint16_t>(crc << 1);
    }
    return static_cast<std::uint16_t>(~crc);
}

const std::uint8_t* payload(const std::uint8_t* frame) { return frame + kPayloadByte; }

// Gathers `bytesPerBlock` bytes from each of the 5 payload blocks, starting at
// `first` within the block.
void gatherBlocks(const std::uint8_t* frame, int first, int bytesPerBlock, std::uint8_t* out)
{
    for (int b = 0; b < 5; ++b)
        std::memcpy(out + b * bytesPerBlock, payload(frame) + b * 18 + first,
                    static_cast<std::size_t>(bytesPerBlock));
}

void scatterBlocks(const std::uint8_t* in, int first, int bytesPerBlock, std::uint8_t* frame)
{
    for (int b = 0; b < 5; ++b)
        std::memcpy(frame + kPayloadByte + b * 18 + first, in + b * bytesPerBlock,
                    static_cast<std::size_t>(bytesPerBlock));
}

// Deinterleaves nPairs code bit pairs out of `coded` and Viterbi-decodes them.
template <typename Index>
void deinterleaveDecode(const std::uint8_t* coded, int nPairs, Index index, std::uint8_t* out)
{
    std::vector<std::uint8_t> pairs(static_cast<std::size_t>(2 * nPairs));
    for (int i = 0; i < nPairs; ++i) {
        const int n = index(i);
        pairs[2 * i] = bitAt(coded, n) ? 1 : 0;
        pairs[2 * i + 1] = bitAt(coded, n + 1) ? 1 : 0;
    }
    viterbiDecode(pairs.data(), nPairs, out);
}

template <typename Index>
void encodeInterleave(const std::uint8_t* data, int nBits, Index index, std::uint8_t* coded)
{
    std::vector<std::uint8_t> conv(static_cast<std::size_t>((2 * nBits + 7) / 8), 0);
    convEncode(data, conv.data(), nBits);
    for (int i = 0; i < nBits; ++i) {
        const int n = index(i);
        setBit(coded, n, bitAt(conv.data(), 2 * i));
        setBit(coded, n + 1, bitAt(conv.data(), 2 * i + 1));
    }
}

} // namespace

std::uint32_t golay24Encode(std::uint32_t data12)
{
    data12 &= 0xFFFu;
    const std::uint32_t c23 = (data12 << 11) | golayRemainder(data12 << 11);
    const std::uint32_t parity = static_cast<std::uint32_t>(std::popcount(c23) & 1);
    return (c23 << 1) | parity;
}

int golay24Decode(std::uint32_t code24, std::uint32_t& data12)
{
    const std::uint32_t c23 = (code24 >> 1) & 0x7FFFFFu;
    const std::uint32_t error = golaySyndromes()[golayRemainder(c23)];
    const std::uint32_t fixed = c23 ^ error;
    const int weight = std::popcount(error);
    // Three corrections plus a parity mismatch means at least four errors.
    if (weight == 3 && ((std::popcount(fixed) + (code24 & 1u)) & 1))
        return -1;
    data12 = fixed >> 11;
    return weight;
}

bool crc16Check(const std::uint8_t* bytes, int length)
{
    const std::uint16_t crc = crc16(bytes, length - 2);
    return bytes[length - 2] == (crc >> 8) && bytes[length - 1] == (crc & 0xFF);
}

void crc16Add(std::uint8_t* bytes, int length)
{
    const std::uint16_t crc = crc16(bytes, length - 2);
    bytes[length - 2] = static_cast<std::uint8_t>(crc >> 8);
    bytes[length - 1] = static_cast<std::uint8_t>(crc & 0xFF);
}

void convEncode(const std::uint8_t* in, std::uint8_t* out, int nBits)
{
    unsigned d1 = 0, d2 = 0, d3 = 0, d4 = 0;
    for (int i = 0; i < nBits; ++i) {
        const unsigned d = bitAt(in, i) ? 1u : 0u;
        setBit(out, 2 * i, ((d + d3 + d4) & 1u) != 0);
        setBit(out, 2 * i + 1, ((d + d1 + d2 + d4) & 1u) != 0);
        d4 = d3;
        d3 = d2;
        d2 = d1;
        d1 = d;
    }
}

int viterbiDecode(const std::uint8_t* pairs, int nPairs, std::uint8_t* out)
{
    // State = the last four input bits, newest in bit 0.
    constexpr int kStates = 16;
    constexpr int kInf = 1 << 20;
    int metric[kStates];
    for (int s = 0; s < kStates; ++s)
        metric[s] = s == 0 ? 0 : kInf;
    std::vector<std::uint8_t> from(static_cast<std::size_t>(nPairs * kStates));
    for (int t = 0; t < nPairs; ++t) {
        int next[kStates];
        for (int s = 0; s < kStates; ++s)
            next[s] = kInf;
        const unsigned r0 = pairs[2 * t], r1 = pairs[2 * t + 1];
        for (int s = 0; s < kStates; ++s) {
            if (metric[s] >= kInf)
                continue;
            const unsigned d1 = s & 1u, d2 = (s >> 1) & 1u, d3 = (s >> 2) & 1u, d4 = (s >> 3) & 1u;
            for (unsigned d = 0; d < 2; ++d) {
                const unsigned g1 = (d + d3 + d4) & 1u;
                const unsigned g2 = (d + d1 + d2 + d4) & 1u;
                const int m = metric[s] + static_cast<int>((g1 ^ r0) + (g2 ^ r1));
                const int ns = ((s << 1) | static_cast<int>(d)) & 0xF;
                if (m < next[ns]) {
                    next[ns] = m;
                    from[static_cast<std::size_t>(t * kStates + ns)] = static_cast<std::uint8_t>(s);
                }
            }
        }
        std::memcpy(metric, next, sizeof(metric));
    }
    // The tail returns the encoder to state 0.
    int state = 0;
    const int dataBits = nPairs - 4;
    for (int t = nPairs - 1; t >= 0; --t) {
        if (t < dataBits)
            setBit(out, t, (state & 1) != 0);
        state = from[static_cast<std::size_t>(t * kStates + state)];
    }
    return metric[0];
}

void writeSync(std::uint8_t frame[kFrameBytes])
{
    for (int i = 0; i < 5; ++i)
        frame[i] = static_cast<std::uint8_t>(kSyncWord >> (32 - 8 * i));
}

bool decodeFich(const std::uint8_t frame[kFrameBytes], Fich& fich)
{
    std::uint8_t decoded[13]{};
    deinterleaveDecode(frame + 5, 100, interleave5x20, decoded);
    std::uint32_t b[4];
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t code = (std::uint32_t{decoded[3 * i]} << 16)
            | (std::uint32_t{decoded[3 * i + 1]} << 8) | decoded[3 * i + 2];
        if (golay24Decode(code, b[i]) < 0)
            return false;
    }
    std::uint8_t f[6];
    f[0] = static_cast<std::uint8_t>(b[0] >> 4);
    f[1] = static_cast<std::uint8_t>(((b[0] << 4) & 0xF0) | ((b[1] >> 8) & 0x0F));
    f[2] = static_cast<std::uint8_t>(b[1]);
    f[3] = static_cast<std::uint8_t>(b[2] >> 4);
    f[4] = static_cast<std::uint8_t>(((b[2] << 4) & 0xF0) | ((b[3] >> 8) & 0x0F));
    f[5] = static_cast<std::uint8_t>(b[3]);
    if (!crc16Check(f, 6))
        return false;
    fich.fi = (f[0] >> 6) & 3;
    fich.cs = (f[0] >> 4) & 3;
    fich.cm = (f[0] >> 2) & 3;
    fich.bn = f[0] & 3;
    fich.bt = (f[1] >> 6) & 3;
    fich.fn = (f[1] >> 3) & 7;
    fich.ft = f[1] & 7;
    fich.dev = (f[2] & 0x40) != 0;
    fich.mr = (f[2] >> 3) & 3;
    fich.voip = (f[2] & 0x04) != 0;
    fich.dt = f[2] & 3;
    fich.dgid = f[3] & 0x7F;
    return true;
}

void encodeFich(const Fich& fich, std::uint8_t frame[kFrameBytes])
{
    std::uint8_t f[6]{};
    f[0] = static_cast<std::uint8_t>(((fich.fi & 3) << 6) | ((fich.cs & 3) << 4) | ((fich.cm & 3) << 2)
                                     | (fich.bn & 3));
    f[1] = static_cast<std::uint8_t>(((fich.bt & 3) << 6) | ((fich.fn & 7) << 3) | (fich.ft & 7));
    f[2] = static_cast<std::uint8_t>((fich.dev ? 0x40 : 0) | ((fich.mr & 3) << 3) | (fich.voip ? 0x04 : 0)
                                     | (fich.dt & 3));
    f[3] = static_cast<std::uint8_t>(fich.dgid & 0x7F);
    crc16Add(f, 6);
    const std::uint32_t b[4] = {
        static_cast<std::uint32_t>((f[0] << 4) | (f[1] >> 4)),
        static_cast<std::uint32_t>(((f[1] & 0x0F) << 8) | f[2]),
        static_cast<std::uint32_t>((f[3] << 4) | (f[4] >> 4)),
        static_cast<std::uint32_t>(((f[4] & 0x0F) << 8) | f[5])};
    std::uint8_t data[13]{};
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t c = golay24Encode(b[i]);
        data[3 * i] = static_cast<std::uint8_t>(c >> 16);
        data[3 * i + 1] = static_cast<std::uint8_t>(c >> 8);
        data[3 * i + 2] = static_cast<std::uint8_t>(c);
    }
    encodeInterleave(data, 100, interleave5x20, frame + 5);
}

bool decodeDataChannel(const std::uint8_t frame[kFrameBytes], int half, std::uint8_t out[20])
{
    std::uint8_t coded[45];
    gatherBlocks(frame, half ? 9 : 0, 9, coded);
    std::uint8_t decoded[23]{};
    deinterleaveDecode(coded, 180, interleave9x20, decoded);
    if (!crc16Check(decoded, 22))
        return false;
    for (int i = 0; i < 20; ++i)
        out[i] = decoded[i] ^ kWhitening[i];
    return true;
}

void encodeDataChannel(const std::uint8_t in[20], int half, std::uint8_t frame[kFrameBytes])
{
    std::uint8_t data[23]{};
    for (int i = 0; i < 20; ++i)
        data[i] = in[i] ^ kWhitening[i];
    crc16Add(data, 22);
    std::uint8_t coded[45]{};
    encodeInterleave(data, 180, interleave9x20, coded);
    scatterBlocks(coded, half ? 9 : 0, 9, frame);
}

bool decodeVd2Data(const std::uint8_t frame[kFrameBytes], std::uint8_t out[10])
{
    std::uint8_t coded[25];
    gatherBlocks(frame, 0, 5, coded);
    std::uint8_t decoded[13]{};
    deinterleaveDecode(coded, 100, interleave5x20, decoded);
    if (!crc16Check(decoded, 12))
        return false;
    for (int i = 0; i < 10; ++i)
        out[i] = decoded[i] ^ kWhitening[i];
    return true;
}

void encodeVd2Data(const std::uint8_t in[10], std::uint8_t frame[kFrameBytes])
{
    std::uint8_t data[13]{};
    for (int i = 0; i < 10; ++i)
        data[i] = in[i] ^ kWhitening[i];
    crc16Add(data, 12);
    std::uint8_t coded[25]{};
    encodeInterleave(data, 100, interleave5x20, coded);
    scatterBlocks(coded, 0, 5, frame);
}

int decodeVd2Voice(const std::uint8_t frame[kFrameBytes], int block, std::uint8_t ambe49[7])
{
    const std::uint8_t* p = payload(frame);
    const int offset = block * 144 + 40;
    std::uint8_t vch[13]{};
    for (int i = 0; i < 104; ++i)
        setBit(vch, i, bitAt(p, offset + interleave26x4(i)));
    for (int i = 0; i < 13; ++i)
        vch[i] ^= kWhitening[i];
    std::memset(ambe49, 0, 7);
    int disagreements = 0;
    for (int k = 0; k < 27; ++k) {
        const int votes = int{bitAt(vch, 3 * k)} + int{bitAt(vch, 3 * k + 1)} + int{bitAt(vch, 3 * k + 2)};
        if (votes == 1 || votes == 2)
            ++disagreements;
        setBit(ambe49, k, votes >= 2);
    }
    for (int k = 0; k < 22; ++k)
        setBit(ambe49, 27 + k, bitAt(vch, 81 + k));
    return disagreements;
}

void encodeVd2Voice(const std::uint8_t ambe49[7], int block, std::uint8_t frame[kFrameBytes])
{
    std::uint8_t vch[13]{};
    for (int k = 0; k < 27; ++k) {
        const bool b = bitAt(ambe49, k);
        setBit(vch, 3 * k, b);
        setBit(vch, 3 * k + 1, b);
        setBit(vch, 3 * k + 2, b);
    }
    for (int k = 0; k < 22; ++k)
        setBit(vch, 81 + k, bitAt(ambe49, 27 + k));
    for (int i = 0; i < 13; ++i)
        vch[i] ^= kWhitening[i];
    std::uint8_t* p = frame + kPayloadByte;
    const int offset = block * 144 + 40;
    for (int i = 0; i < 104; ++i)
        setBit(p, offset + interleave26x4(i), bitAt(vch, i));
}

std::string callsignText(const std::uint8_t* field, int length)
{
    std::string s;
    for (int i = 0; i < length; ++i) {
        const auto c = static_cast<char>(field[i]);
        s.push_back(c >= 0x20 && c < 0x7F ? c : ' ');
    }
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    while (!s.empty() && s.front() == ' ')
        s.erase(s.begin());
    return s;
}

} // namespace AetherSDR::ysf
