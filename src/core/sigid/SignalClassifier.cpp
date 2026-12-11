// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sigid/SignalClassifier.h"

#include "core/dmr/DmrIqReceiver.h"
#include "core/ysf/YsfIqReceiver.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <numeric>
#include <set>

namespace AetherSDR::sigid {

namespace {

using cd = std::complex<double>;
constexpr double kPi = std::numbers::pi;

constexpr double kBaseTargetHz = 48000.0;
constexpr double kChannelCutoffHz = 9000.0;
constexpr double kBlockSeconds = 0.01;
constexpr int kHistoryBlocks = 1000;       // 10 s of floor history
constexpr int kWarmupBlocks = 200;         // 2 s before the floor is trusted
constexpr double kTriggerDb = 8.0;
constexpr int kTriggerBlocks = 6;          // 60 ms over the trigger (P25 data bursts are ~100 ms)
constexpr double kReleaseDb = 4.0;
constexpr int kReleaseBlocks = 30;         // 300 ms under the release level
constexpr double kPrerollSeconds = 0.25;
constexpr double kEarlySeconds = 2.0;
constexpr double kMaxBurstSeconds = 8.0;
constexpr double kOnDb = 6.0;              // a block counts as "signal" for the statistics

constexpr double kCtcss[] = {
    67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5,
    107.2, 110.9, 114.8, 118.8, 123.0, 127.3, 131.8, 136.5, 141.3, 146.2, 151.4, 156.7,
    159.8, 162.2, 165.5, 167.9, 171.3, 173.8, 177.3, 179.9, 183.5, 186.2, 189.9, 192.8,
    196.6, 199.5, 203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1};

std::string format(const char* fmt, ...)
{
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    return buf;
}

void fft(std::vector<cd>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const cd wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            cd w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const cd u = a[i + k];
                const cd v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

std::size_t nextPow2(std::size_t n)
{
    std::size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

std::vector<double> hann(std::size_t n)
{
    std::vector<double> w(n);
    for (std::size_t i = 0; i < n; ++i)
        w[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(n));
    return w;
}

// Welch power spectrum, scaled so the bins sum to the mean power of x.
// Bin k is frequency (k < n/2 ? k : k - n) * rate / n.
template <typename T>
std::vector<double> welch(const std::vector<T>& x, std::size_t nfft)
{
    std::vector<double> psd(nfft, 0.0);
    if (x.empty())
        return psd;
    const std::size_t seg = std::min(nfft, x.size());
    const auto w = hann(seg);
    double w2 = 0.0;
    for (double v : w)
        w2 += v * v;
    const std::size_t hop = std::max<std::size_t>(seg / 2, 1);
    int segments = 0;
    std::vector<cd> buf(nfft);
    for (std::size_t start = 0; start + seg <= x.size(); start += hop) {
        std::fill(buf.begin(), buf.end(), cd{});
        for (std::size_t i = 0; i < seg; ++i)
            buf[i] = cd(x[start + i]) * w[i];
        fft(buf);
        for (std::size_t k = 0; k < nfft; ++k)
            psd[k] += std::norm(buf[k]);
        ++segments;
    }
    // Parseval: sum_k |X_k|^2 = nfft * sum_i |x_i w_i|^2, and E|x w|^2 = mean|x|^2 * w2.
    const double scale = 1.0 / (static_cast<double>(segments) * w2 * static_cast<double>(nfft));
    for (double& v : psd)
        v *= scale;
    return psd;
}

double binFreq(std::size_t k, std::size_t n, double rate)
{
    const double kk = k < n / 2 ? static_cast<double>(k) : static_cast<double>(k) - static_cast<double>(n);
    return kk * rate / static_cast<double>(n);
}

std::uint16_t crcX25(const std::uint8_t* data, std::size_t n)
{
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0x8408) : static_cast<std::uint16_t>(crc >> 1);
    }
    return static_cast<std::uint16_t>(crc ^ 0xFFFF);
}

// HDLC deframing of NRZI-decoded bits (1 = no tone change): flags, bit
// unstuffing, aborts, FCS check. Frames come back without the FCS.
void hdlcFrames(const std::vector<std::uint8_t>& bits, std::vector<std::vector<std::uint8_t>>& out)
{
    std::vector<std::uint8_t> cur;
    bool inFrame = false;
    int ones = 0;
    unsigned shift = 0;
    for (std::uint8_t b : bits) {
        shift = ((shift << 1) | b) & 0xFF;
        if (shift == 0x7E) {   // flag: the last 7 data bits pushed were its 0111111
            if (inFrame && cur.size() >= 7) {
                const std::size_t n = cur.size() - 7;
                if (n % 8 == 0 && n / 8 >= 17) {
                    std::vector<std::uint8_t> bytes(n / 8, 0);
                    for (std::size_t i = 0; i < n; ++i)
                        bytes[i / 8] |= static_cast<std::uint8_t>(cur[i] << (i % 8));
                    const std::size_t len = bytes.size() - 2;
                    const std::uint16_t fcs = static_cast<std::uint16_t>(bytes[len] | (bytes[len + 1] << 8));
                    if (crcX25(bytes.data(), len) == fcs) {
                        bytes.resize(len);
                        out.push_back(std::move(bytes));
                    }
                }
            }
            inFrame = true;
            cur.clear();
            ones = 0;
            continue;
        }
        if (!inFrame)
            continue;
        if (b) {
            if (++ones > 6) {   // abort
                inFrame = false;
                cur.clear();
                continue;
            }
            cur.push_back(1);
        } else {
            if (ones == 5) {   // stuffed zero
                ones = 0;
                continue;
            }
            ones = 0;
            cur.push_back(0);
        }
        if (cur.size() > 8 * 400)
            inFrame = false;
    }
}

// FM discriminator (Hz) of `z` re-centred on centreHz, after a low-pass at
// cutoffHz (0 = none). A narrower filter keeps noise clicks out of weak packets.
std::vector<float> discriminator(const std::vector<std::complex<float>>& z, double fs, double centreHz,
                                 double cutoffHz)
{
    std::vector<float> taps;
    if (cutoffHz > 0.0) {
        const int n = 2 * static_cast<int>(std::lround(fs / cutoffHz * 2.0)) + 1;
        const double fc = cutoffHz / fs;
        double sum = 0.0;
        for (int i = 0; i < n; ++i) {
            const double t = i - (n - 1) / 2.0;
            const double sinc = t == 0.0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * t) / (kPi * t);
            const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * i / (n - 1)) + 0.08 * std::cos(4.0 * kPi * i / (n - 1));
            taps.push_back(static_cast<float>(sinc * w));
            sum += taps.back();
        }
        for (float& t : taps)
            t = static_cast<float>(t / sum);
    }
    const std::size_t n = z.size();
    std::vector<cd> mixed(n);
    const double step = -2.0 * kPi * centreHz / fs;
    for (std::size_t i = 0; i < n; ++i)
        mixed[i] = cd(z[i]) * std::polar(1.0, step * static_cast<double>(i));
    if (!taps.empty()) {
        std::vector<cd> f(n);
        const std::size_t half = taps.size() / 2;
        for (std::size_t i = 0; i < n; ++i) {
            cd acc;
            for (std::size_t k = 0; k < taps.size(); ++k) {
                const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i + k) - static_cast<std::ptrdiff_t>(half);
                if (j >= 0 && j < static_cast<std::ptrdiff_t>(n))
                    acc += mixed[static_cast<std::size_t>(j)] * static_cast<double>(taps[k]);
            }
            f[i] = acc;
        }
        mixed.swap(f);
    }
    std::vector<float> d(n, 0.0f);
    for (std::size_t i = 1; i < n; ++i)
        d[i] = static_cast<float>(std::arg(mixed[i] * std::conj(mixed[i - 1])) * fs / (2.0 * kPi));
    return d;
}

} // namespace

const char* kindName(Kind kind)
{
    switch (kind) {
    case Kind::Unknown: return "Unknown";
    case Kind::TooShort: return "Too short";
    case Kind::Carrier: return "Carrier";
    case Kind::AnalogFm: return "Analog FM";
    case Kind::FmTone: return "FM tone";
    case Kind::Am: return "AM";
    case Kind::Afsk1200: return "Packet 1200";
    case Kind::Fsk9600: return "Packet 9600";
    case Kind::Dmr: return "DMR";
    case Kind::Fusion: return "Fusion";
    case Kind::P25: return "P25";
    case Kind::Fsk4_4800: return "4FSK 4800";
    case Kind::Fsk4_2400: return "4FSK 2400";
    case Kind::Gmsk4800: return "GMSK 4800";
    }
    return "Unknown";
}

std::vector<std::vector<std::uint8_t>> decodeAfsk1200(const std::vector<float>& d, double rate)
{
    std::vector<std::vector<std::uint8_t>> frames;
    const double sps = rate / 1200.0;
    const int window = std::max(4, static_cast<int>(std::lround(sps)));
    if (d.size() < static_cast<std::size_t>(window) * 64)
        return frames;

    // Sliding-window tone energies: mark 1200 Hz, space 2200 Hz.
    std::vector<float> markMag(d.size(), 0.0f), spaceMag(d.size(), 0.0f);
    const double w1 = 2.0 * kPi * 1200.0 / rate;
    const double w2 = 2.0 * kPi * 2200.0 / rate;
    cd acc1, acc2;
    for (std::size_t n = 0; n < d.size(); ++n) {
        if (n % 4096 == 0) {   // recompute to keep rounding from drifting
            acc1 = acc2 = cd{};
            const std::size_t from = n >= static_cast<std::size_t>(window) ? n - window : 0;
            for (std::size_t k = from; k < n; ++k) {
                acc1 += static_cast<double>(d[k]) * std::polar(1.0, -w1 * static_cast<double>(k));
                acc2 += static_cast<double>(d[k]) * std::polar(1.0, -w2 * static_cast<double>(k));
            }
        }
        acc1 += static_cast<double>(d[n]) * std::polar(1.0, -w1 * static_cast<double>(n));
        acc2 += static_cast<double>(d[n]) * std::polar(1.0, -w2 * static_cast<double>(n));
        if (n >= static_cast<std::size_t>(window)) {
            const std::size_t o = n - window;
            acc1 -= static_cast<double>(d[o]) * std::polar(1.0, -w1 * static_cast<double>(o));
            acc2 -= static_cast<double>(d[o]) * std::polar(1.0, -w2 * static_cast<double>(o));
        }
        markMag[n] = static_cast<float>(std::abs(acc1));
        spaceMag[n] = static_cast<float>(std::abs(acc2));
    }

    std::set<std::vector<std::uint8_t>> seen;
    constexpr int kPhases = 8;
    // Transmitters' pre-emphasis and audio chains leave the two tones at
    // different levels ("twist"); try a few balances.
    std::vector<float> mark(d.size());
    for (float twist : {1.0f, 0.5f, 2.0f, 0.25f, 4.0f}) {
    for (std::size_t i = 0; i < d.size(); ++i)
        mark[i] = markMag[i] - twist * spaceMag[i];
    for (int p = 0; p < kPhases; ++p) {
        const double phase = sps * p / kPhases;
        std::vector<std::uint8_t> bits;
        bits.reserve(static_cast<std::size_t>(d.size() / sps) + 1);
        int prev = -1;
        for (double t = phase + window; t < static_cast<double>(d.size()); t += sps) {
            const int tone = mark[static_cast<std::size_t>(t)] > 0.0f ? 1 : 0;
            if (prev >= 0)
                bits.push_back(tone == prev ? 1 : 0);   // NRZI
            prev = tone;
        }
        std::vector<std::vector<std::uint8_t>> found;
        hdlcFrames(bits, found);
        for (auto& f : found)
            if (seen.insert(f).second)
                frames.push_back(std::move(f));
    }
    }
    return frames;
}

std::string describeAx25(const std::vector<std::uint8_t>& f, bool* aprs)
{
    if (aprs)
        *aprs = false;
    const auto call = [&](std::size_t at, bool* repeated) {
        std::string c;
        for (std::size_t i = 0; i < 6; ++i) {
            const char ch = static_cast<char>(f[at + i] >> 1);
            if (ch != ' ')
                c += (ch >= 0x20 && ch < 0x7F) ? ch : '?';
        }
        const int ssid = (f[at + 6] >> 1) & 0x0F;
        if (ssid)
            c += "-" + std::to_string(ssid);
        if (repeated)
            *repeated = (f[at + 6] & 0x80) != 0;
        return c;
    };
    if (f.size() < 16)
        return "(short frame)";
    std::size_t at = 0;
    std::vector<std::size_t> addrs;
    while (at + 7 <= f.size() && addrs.size() < 10) {
        addrs.push_back(at);
        at += 7;
        if (f[at - 1] & 1)
            break;
    }
    if (addrs.size() < 2 || at >= f.size())
        return "(bad address field)";
    std::string text = call(addrs[1], nullptr) + ">" + call(addrs[0], nullptr);
    for (std::size_t i = 2; i < addrs.size(); ++i) {
        bool rep = false;
        const std::string c = call(addrs[i], &rep);
        text += "," + c + (rep ? "*" : "");
    }
    const std::uint8_t control = f[at++];
    const bool ui = (control & 0xEF) == 0x03;
    std::size_t info = at;
    if (ui && at < f.size()) {
        if (aprs)
            *aprs = f[at] == 0xF0;
        info = at + 1;
    }
    text += ": ";
    for (std::size_t i = info; i < f.size(); ++i) {
        const auto ch = static_cast<char>(f[i]);
        text += (f[i] >= 0x20 && f[i] < 0x7F) ? ch : '.';
    }
    return text;
}

P25Scan scanP25(const std::vector<float>& d, double rate)
{
    P25Scan out;
    // Frame sync 0x5575F5FF77FF: 24 dibits, P25 C4FM mapping 01=+3 00=+1 10=-1 11=-3.
    constexpr std::uint64_t kSync = 0x5575F5FF77FFull;
    const auto level = [](int dibit) { return dibit == 1 ? 3.0 : dibit == 0 ? 1.0 : dibit == 2 ? -1.0 : -3.0; };
    std::array<double, 24> sync{};
    for (int i = 0; i < 24; ++i)
        sync[i] = level(static_cast<int>((kSync >> (46 - 2 * i)) & 3));
    const double sps = rate / 4800.0;
    const int isps = std::max(2, static_cast<int>(std::lround(sps)));
    const std::size_t n = d.size();
    const std::size_t span = static_cast<std::size_t>(std::lround(56 * sps)) + isps;   // sync + start of NID
    if (n < span + 1)
        return out;

    // Integrate over one symbol, remove the median carrier offset.
    std::vector<float> sorted(d);
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const double med = sorted[sorted.size() / 2];
    std::vector<double> m(n, 0.0);
    double run = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        run += d[i] - med;
        if (i >= static_cast<std::size_t>(isps))
            run -= d[i - isps] - med;
        m[i] = run / isps;
    }
    // Normalised correlation against the sync, sampled at symbol centres.
    double tmean = 0.0, tnorm = 0.0;
    for (double v : sync) tmean += v / 24.0;
    for (double v : sync) tnorm += (v - tmean) * (v - tmean);
    tnorm = std::sqrt(tnorm);
    std::array<int, 4096> nacVotes{};
    std::size_t i = 0;
    const std::size_t last = n - span;
    while (i < last) {
        double sx = 0.0, sxx = 0.0, sxt = 0.0;
        for (int k = 0; k < 24; ++k) {
            const double v = m[i + static_cast<std::size_t>(std::lround(k * sps))];
            sx += v;
            sxx += v * v;
            sxt += v * (sync[k] - tmean);
        }
        const double var = sxx - sx * sx / 24.0;
        const double c = var > 0.0 ? sxt / (std::sqrt(var) * tnorm) : 0.0;
        if (std::abs(c) < 0.8) {
            ++i;
            continue;
        }
        // Best alignment within a symbol.
        std::size_t best = i;
        double bestC = c;
        for (std::size_t j = i + 1; j < std::min(last, i + static_cast<std::size_t>(isps)); ++j) {
            double a = 0.0, aa = 0.0, at = 0.0;
            for (int k = 0; k < 24; ++k) {
                const double v = m[j + static_cast<std::size_t>(std::lround(k * sps))];
                a += v; aa += v * v; at += v * (sync[k] - tmean);
            }
            const double vv = aa - a * a / 24.0;
            const double cc = vv > 0.0 ? at / (std::sqrt(vv) * tnorm) : 0.0;
            if (std::abs(cc) > std::abs(bestC)) { bestC = cc; best = j; }
        }
        const double pol = bestC > 0.0 ? 1.0 : -1.0;
        // The sync's mean |level| is (18*3 + 6*1)/24 = 2.5 units (1 unit = the inner
        // deviation); decisions are at 0 and +-2 units.
        double meanAbs = 0.0;
        for (int k = 0; k < 24; ++k)
            meanAbs += std::abs(m[best + static_cast<std::size_t>(std::lround(k * sps))]);
        const double unit = std::max(meanAbs / 24.0 / 2.5, 1e-6);
        int nid = 0;
        for (int k = 24; k < 32; ++k) {   // first 8 NID dibits: NAC (12 bits) + DUID (4 bits)
            const double v = pol * m[best + static_cast<std::size_t>(std::lround(k * sps))];
            const int dibit = v > 2.0 * unit ? 1 : v > 0.0 ? 0 : v > -2.0 * unit ? 2 : 3;
            nid = (nid << 2) | dibit;
        }
        ++out.syncs;
        ++nacVotes[static_cast<std::size_t>(nid >> 4)];
        ++out.duidCount[nid & 0xF];
        i = best + static_cast<std::size_t>(std::lround(60 * sps));   // past this sync and NID start
    }
    if (out.syncs > 0) {
        const auto it = std::max_element(nacVotes.begin(), nacVotes.end());
        out.nac = static_cast<int>(it - nacVotes.begin());
        out.nacHits = *it;
    }
    return out;
}

Analysis analyse(const Burst& b)
{
    Analysis a;
    a.startSeconds = b.startSeconds;
    a.durationSeconds = b.durationSeconds;
    a.peakDb = b.peakDb;
    a.ongoing = b.ongoing;

    const double fs = b.rateHz;
    const std::size_t n = b.baseband.size();
    const double floor = std::max(b.floorPower, 1e-20);

    // Which 10 ms blocks hold signal.
    const std::size_t blockLen = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(fs * kBlockSeconds)));
    std::vector<std::uint8_t> on(n, 0);
    std::size_t onSamples = 0;
    double onPower = 0.0;
    for (std::size_t start = 0; start < n; start += blockLen) {
        const std::size_t end = std::min(n, start + blockLen);
        double p = 0.0;
        for (std::size_t i = start; i < end; ++i)
            p += std::norm(b.baseband[i]);
        p /= static_cast<double>(end - start);
        if (p > floor * std::pow(10.0, kOnDb / 10.0)) {
            std::fill(on.begin() + start, on.begin() + end, 1);
            onSamples += end - start;
            onPower += p * static_cast<double>(end - start);
        }
    }
    const double onSeconds = static_cast<double>(onSamples) / fs;
    a.snrDb = onSamples ? 10.0 * std::log10(onPower / static_cast<double>(onSamples) / floor) : 0.0;

    // Protocol decoders win outright.
    if (b.ysfFichOk > 0) {
        a.kind = Kind::Fusion;
        a.confidence = b.ysfFichOk >= 3 ? 99 : 90;
        a.label = "Yaesu System Fusion (C4FM digital voice)";
        if (!b.ysfText.empty())
            a.evidence.push_back(b.ysfText);
        a.evidence.push_back(format("%d Fusion frame header(s) decoded with good checksums", b.ysfFichOk));
        if (b.ysfVoiceFrames > 0)
            a.evidence.push_back(format("%d voice frames", b.ysfVoiceFrames));
    } else if (b.dmrSyncs >= 2) {
        a.kind = Kind::Dmr;
        a.confidence = b.dmrSyncs >= 5 ? 99 : 85;
        a.label = "DMR (Tier II digital voice)";
        if (!b.dmrText.empty())
            a.evidence.push_back(b.dmrText);
        a.evidence.push_back(format("%d DMR sync patterns found", b.dmrSyncs));
        if (b.dmrVoiceBursts > 0)
            a.evidence.push_back(format("%d voice bursts", b.dmrVoiceBursts));
    }

    if (onSeconds < 0.08) {
        if (a.kind == Kind::Unknown) {
            a.kind = Kind::TooShort;
            a.label = format("Too short to identify (%.0f ms of signal)", onSeconds * 1000.0);
        }
        a.evidence.push_back(format("Peak %.0f dB over the noise floor", b.peakDb));
        return a;
    }

    // ---- Spectrum: occupied bandwidth, centre, carrier share. ----
    constexpr std::size_t kSpecFft = 4096;
    const auto psd = welch(b.baseband, kSpecFft);
    std::size_t passBins = 0;
    for (std::size_t k = 0; k < kSpecFft; ++k)
        if (std::abs(binFreq(k, kSpecFft, fs)) < kChannelCutoffHz)
            ++passBins;
    const double noiseBin = floor / static_cast<double>(std::max<std::size_t>(passBins, 1));
    std::vector<std::pair<double, double>> excess;   // (freq, power), ascending freq
    for (std::size_t i = 0; i < kSpecFft; ++i) {
        const std::size_t k = (i + kSpecFft / 2) % kSpecFft;
        const double f = binFreq(k, kSpecFft, fs);
        if (std::abs(f) < 8500.0)
            excess.emplace_back(f, std::max(0.0, psd[k] - noiseBin));
    }
    double total = 0.0, centroid = 0.0;
    std::size_t peakIdx = 0;
    for (std::size_t i = 0; i < excess.size(); ++i) {
        total += excess[i].second;
        centroid += excess[i].first * excess[i].second;
        if (excess[i].second > excess[peakIdx].second)
            peakIdx = i;
    }
    double carrierShare = 0.0;
    if (total > 0.0) {
        centroid /= total;
        double acc = 0.0, lo = excess.front().first, hi = excess.back().first;
        bool loSet = false;
        for (const auto& [f, p] : excess) {
            acc += p;
            if (!loSet && acc >= 0.005 * total) { lo = f; loSet = true; }
            if (acc >= 0.995 * total) { hi = f; break; }
        }
        a.bandwidthHz = std::max(fs / kSpecFft, hi - lo);
        double near = 0.0;
        for (std::size_t i = peakIdx >= 3 ? peakIdx - 3 : 0; i < std::min(excess.size(), peakIdx + 4); ++i)
            near += excess[i].second;
        carrierShare = near / total;
    }

    // ---- FM discriminator around the signal's centre. ----
    const std::vector<float> d = discriminator(b.baseband, fs, centroid, 0.0);
    // P25 sync search on a channel-filtered discriminator (C4FM fits in +-5 kHz).
    const P25Scan p25 = a.kind == Kind::Unknown ? scanP25(discriminator(b.baseband, fs, centroid, 5500.0), fs)
                                                : P25Scan{};
    a.p25Syncs = p25.syncs;
    a.p25Nac = p25.nac;
    double mean = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        if (on[i])
            mean += d[i];
    mean = onSamples ? mean / static_cast<double>(onSamples) : 0.0;
    a.centreHz = centroid + mean;

    // Lightly smoothed deviation for statistics and the level histogram.
    const int smooth = std::max(1, static_cast<int>(std::lround(fs / 9600.0)));
    std::vector<float> ds(n, 0.0f);
    {
        double run = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            run += d[i] - mean;
            if (i >= static_cast<std::size_t>(smooth))
                run -= d[i - smooth] - mean;
            ds[i] = static_cast<float>(run / smooth);
        }
    }
    std::vector<float> absDev;
    absDev.reserve(onSamples);
    double sq = 0.0;
    constexpr int kHistBins = 160;   // 50 Hz bins, -4 .. +4 kHz
    std::vector<double> hist(kHistBins, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (!on[i])
            continue;
        sq += static_cast<double>(ds[i]) * ds[i];
        absDev.push_back(std::abs(ds[i]));
        const int bin = static_cast<int>(std::floor((ds[i] + 4000.0) / 50.0));
        if (bin >= 0 && bin < kHistBins)
            hist[bin] += 1.0;
    }
    if (!absDev.empty()) {
        a.deviationRmsHz = std::sqrt(sq / static_cast<double>(absDev.size()));
        const std::size_t k = absDev.size() * 99 / 100;
        std::nth_element(absDev.begin(), absDev.begin() + k, absDev.end());
        a.deviationPeakHz = absDev[k];
    }
    {
        std::vector<double> h(kHistBins, 0.0);
        for (int i = 0; i < kHistBins; ++i)
            for (int j = std::max(0, i - 3); j <= std::min(kHistBins - 1, i + 3); ++j)
                h[i] += hist[j];
        const double top = *std::max_element(h.begin(), h.end());
        std::vector<std::pair<int, double>> peaks;
        for (int i = 1; i + 1 < kHistBins; ++i)
            if (h[i] >= h[i - 1] && h[i] > h[i + 1] && h[i] > 0.3 * top)
                peaks.emplace_back(i, h[i]);
        // Merge peaks closer than 400 Hz; between two peaks there must be a dip.
        std::vector<std::pair<int, double>> merged;
        for (const auto& p : peaks) {
            if (!merged.empty()) {
                const auto& q = merged.back();
                double dip = top;
                for (int j = q.first; j <= p.first; ++j)
                    dip = std::min(dip, h[j]);
                if ((p.first - q.first) * 50 < 400 || dip > 0.85 * std::min(p.second, q.second)) {
                    if (p.second > q.second)
                        merged.back() = p;
                    continue;
                }
            }
            merged.push_back(p);
        }
        a.fskLevels = static_cast<int>(merged.size());
    }

    // ---- Symbol-rate lines: spectrum of |d'| (transitions). ----
    struct Line { double rate; double strength; };
    std::vector<Line> lines;
    {
        std::vector<double> e(n, 0.0);
        double em = 0.0;
        for (std::size_t i = 2; i < n; ++i)
            if (on[i] && on[i - 2]) {
                const double v1 = 0.5 * (d[i] + d[i - 1]);
                const double v0 = 0.5 * (d[i - 1] + d[i - 2]);
                e[i] = std::abs(v1 - v0);
                em += e[i];
            }
        em = onSamples ? em / static_cast<double>(onSamples) : 0.0;
        for (std::size_t i = 0; i < n; ++i)
            if (e[i] != 0.0)
                e[i] -= em;
        const std::size_t m = std::min<std::size_t>(nextPow2(n), 1u << 19);
        std::vector<cd> buf(m);
        const auto w = hann(std::min(n, m));
        for (std::size_t i = 0; i < std::min(n, m); ++i)
            buf[i] = e[i] * w[i];
        fft(buf);
        const double res = fs / static_cast<double>(m);
        for (double rate : {1200.0, 2400.0, 4800.0, 9600.0}) {
            if (rate > fs / 2.0 - 500.0)
                continue;
            const auto bin = [&](double f) { return static_cast<std::size_t>(std::lround(f / res)); };
            double peak = 0.0;
            for (std::size_t k = bin(rate * 0.995); k <= bin(rate * 1.005); ++k)
                peak = std::max(peak, std::abs(buf[k]));
            std::vector<double> around;
            for (std::size_t k = bin(rate * 0.9); k <= bin(rate * 1.1); ++k)
                around.push_back(std::abs(buf[k]));
            std::nth_element(around.begin(), around.begin() + around.size() / 2, around.end());
            const double med = std::max(around[around.size() / 2], 1e-12);
            lines.push_back({rate, peak / med});
        }
    }
    const Line* bestLine = nullptr;
    for (const auto& l : lines)
        if (l.strength >= 6.0 && (!bestLine || l.strength > bestLine->strength * 1.5
                                  || (l.rate < bestLine->rate && l.strength * 1.5 > bestLine->strength)))
            bestLine = &l;
    if (bestLine)
        a.symbolRate = bestLine->rate;

    // ---- Audio content of the discriminator. ----
    double afskShare = 0.0, toneShare = 0.0;
    {
        std::vector<double> audio(n, 0.0);
        for (std::size_t i = 0; i < n; ++i)
            audio[i] = on[i] ? d[i] - mean : 0.0;
        constexpr std::size_t kAudioFft = 8192;
        const auto ap = welch(audio, kAudioFft);
        const double res = fs / kAudioFft;
        const auto band = [&](double lo, double hi) {
            double s = 0.0;
            for (std::size_t k = static_cast<std::size_t>(lo / res); k <= static_cast<std::size_t>(hi / res); ++k)
                s += ap[k];
            return s;
        };
        const double voice = band(300.0, 3000.0);
        if (voice > 0.0) {
            afskShare = (band(1100.0, 1300.0) + band(2100.0, 2300.0)) / voice;
            std::size_t pk = static_cast<std::size_t>(300.0 / res);
            for (std::size_t k = pk; k <= static_cast<std::size_t>(3000.0 / res); ++k)
                if (ap[k] > ap[pk])
                    pk = k;
            toneShare = band((static_cast<double>(pk) - 3) * res, (static_cast<double>(pk) + 3) * res) / voice;
            a.toneHz = static_cast<double>(pk) * res;
        }

        // CTCSS: decimate to about 2 kS/s, long FFT.
        const int dec = std::max(1, static_cast<int>(std::lround(fs / 2000.0)));
        const double lrate = fs / dec;
        std::vector<double> low;
        low.reserve(n / dec + 1);
        for (std::size_t i = 0; i + dec <= n; i += dec) {
            double s = 0.0;
            for (int j = 0; j < dec; ++j)
                s += audio[i + j];
            low.push_back(s / dec);
        }
        if (low.size() >= 512) {
            const std::size_t m = nextPow2(low.size());
            const auto w = hann(low.size());
            double wsum = 0.0;
            std::vector<cd> buf(m);
            for (std::size_t i = 0; i < low.size(); ++i) {
                buf[i] = low[i] * w[i];
                wsum += w[i];
            }
            fft(buf);
            const double res2 = lrate / static_cast<double>(m);
            const double onFrac = std::max(0.05, onSeconds / (static_cast<double>(n) / fs));
            std::vector<double> mags;
            for (std::size_t k = static_cast<std::size_t>(60.0 / res2); k <= static_cast<std::size_t>(260.0 / res2); ++k)
                mags.push_back(std::abs(buf[k]));
            std::nth_element(mags.begin(), mags.begin() + mags.size() / 2, mags.end());
            const double med = std::max(mags[mags.size() / 2], 1e-12);
            double bestAmp = 0.0, bestRatio = 0.0, bestTone = 0.0;
            for (double tone : kCtcss) {
                double pk = 0.0;
                for (std::size_t k = static_cast<std::size_t>((tone - 0.8) / res2);
                     k <= static_cast<std::size_t>((tone + 0.8) / res2); ++k)
                    pk = std::max(pk, std::abs(buf[k]));
                const double amp = 2.0 * pk / wsum / onFrac;   // Hz of deviation while on
                if (pk / med > bestRatio) {
                    bestRatio = pk / med;
                    bestAmp = amp;
                    bestTone = tone;
                }
            }
            if (bestRatio >= 8.0 && bestAmp >= 100.0)
                a.ctcssHz = bestTone;
        }
    }

    // Envelope variation (AM vs constant-envelope FM).
    double envCv = 0.0;
    {
        double s = 0.0, s2 = 0.0;
        for (std::size_t i = 0; i < n; ++i)
            if (on[i]) {
                const double v = std::abs(b.baseband[i]);
                s += v;
                s2 += v * v;
            }
        if (onSamples) {
            const double m1 = s / onSamples;
            envCv = std::sqrt(std::max(0.0, s2 / onSamples - m1 * m1)) / std::max(m1, 1e-20);
        }
    }

    // ---- AX.25 packets. ----
    // Several channel widths: weak packets decode better through a narrower filter.
    {
        std::set<std::vector<std::uint8_t>> seen;
        const auto take = [&](std::vector<std::vector<std::uint8_t>> found) {
            for (auto& f : found)
                if (seen.insert(f).second)
                    a.packets.push_back(std::move(f));
        };
        take(decodeAfsk1200(d, fs));
        if (a.kind == Kind::Unknown)
            for (double cutoff : {6500.0, 4500.0})
                take(decodeAfsk1200(discriminator(b.baseband, fs, centroid, cutoff), fs));
    }

    // ---- Decide. ----
    auto& ev = a.evidence;
    const auto lineText = [&]() {
        for (const auto& l : lines)
            if (l.rate == a.symbolRate)
                return format("Symbol-rate line at %.0f Hz (%.0fx the background)", l.rate, l.strength);
        return std::string("No symbol-rate line (not a digital mode)");
    };
    if (a.kind == Kind::Unknown) {
        if (p25.nacHits >= 2) {
            a.kind = Kind::P25;
            a.confidence = p25.nacHits >= 5 ? 97 : 85;
            a.label = format("P25 phase 1 (C4FM), NAC %03X", p25.nac);
            static const char* names[16] = {"HDU voice header", nullptr, nullptr, "TDU terminator", nullptr,
                                            "LDU1 voice", nullptr, "TSDU trunking", nullptr, nullptr,
                                            "LDU2 voice", nullptr, "PDU data packet", nullptr, nullptr,
                                            "TDULC terminator"};
            std::string units;
            int voice = 0, data = 0, tsdu = 0;
            for (int u = 0; u < 16; ++u) {
                if (!names[u] || p25.duidCount[u] == 0)
                    continue;
                if (!units.empty()) units += ", ";
                units += format("%d %s", p25.duidCount[u], names[u]);
                if (u == 0 || u == 5 || u == 10) voice += p25.duidCount[u];
                if (u == 12) data += p25.duidCount[u];
                if (u == 7) tsdu += p25.duidCount[u];
            }
            if (tsdu > voice && tsdu > data) a.label += ", trunking control";
            else if (voice > data) a.label += ", voice";
            else if (data > 0) a.label += ", data";
            ev.push_back(format("%d P25 frame syncs, %d of them with NAC %03X", p25.syncs, p25.nacHits, p25.nac));
            if (!units.empty())
                ev.push_back("Data units: " + units);
        } else if (!a.packets.empty()) {
            a.kind = Kind::Afsk1200;
            a.confidence = 99;
            bool allAprs = true;
            for (const auto& p : a.packets) {
                bool aprs = false;
                ev.push_back(describeAx25(p, &aprs));
                allAprs = allAprs && aprs;
            }
            a.label = allAprs ? "APRS packet (AX.25, 1200-baud AFSK)" : "AX.25 packet (1200-baud AFSK)";
            ev.push_back(format("%d packet(s) decoded with good checksums", static_cast<int>(a.packets.size())));
        } else if (a.bandwidthHz < 150.0 || (carrierShare > 0.85 && a.deviationRmsHz < 200.0)) {
            a.kind = Kind::Carrier;
            a.confidence = 85;
            a.label = "Unmodulated carrier";
            ev.push_back(format("Nearly all the power in a %.0f Hz wide line", std::max(a.bandwidthHz, fs / kSpecFft)));
        } else if (a.symbolRate == 4800.0) {
            const bool four = a.fskLevels >= 3 || (a.fskLevels == 0 && a.deviationPeakHz > 1700.0);
            if (four) {
                a.kind = Kind::Fsk4_4800;
                a.confidence = a.fskLevels == 4 ? 70 : 55;
                a.label = "4-level FSK at 4800 baud: P25 phase 1 likely (no DMR or Fusion sync found)";
            } else {
                a.kind = Kind::Gmsk4800;
                a.confidence = a.fskLevels == 2 ? 70 : 55;
                a.label = "2-level FSK/GMSK at 4800 baud: D-STAR likely";
            }
        } else if (a.symbolRate == 9600.0) {
            a.kind = Kind::Fsk9600;
            a.confidence = 60;
            a.label = "9600-baud FSK: G3RUH packet likely";
        } else if (a.symbolRate == 1200.0
                   || (afskShare > 0.22 && a.deviationRmsHz > 500.0 && toneShare < 0.5
                       && (std::abs(a.toneHz - 1200.0) < 100.0 || std::abs(a.toneHz - 2200.0) < 100.0))) {
            a.kind = Kind::Afsk1200;
            a.confidence = a.symbolRate == 1200.0 ? 75 : 55;
            a.label = "1200-baud AFSK packet (no frame decoded: weak or collided)";
        } else if (a.symbolRate == 2400.0) {
            a.kind = Kind::Fsk4_2400;
            a.confidence = 55;
            a.label = "FSK at 2400 baud: NXDN or dPMR likely";
        } else if (envCv > 0.3 && a.deviationRmsHz < 400.0 && a.snrDb > 15.0) {
            a.kind = Kind::Am;
            a.confidence = 50;
            a.label = "AM";
            ev.push_back(format("Envelope varies %.0f%% (FM would be steady)", envCv * 100.0));
        } else if (toneShare > 0.6 && a.deviationRmsHz > 150.0) {
            a.kind = Kind::FmTone;
            a.confidence = 70;
            a.label = format("FM with a steady %.0f Hz audio tone", a.toneHz);
        } else if (onSeconds < 0.5 && a.ctcssHz == 0.0) {
            // Nobody talks in half-second bursts: a short undecoded burst is data.
            a.kind = Kind::Unknown;
            a.confidence = 40;
            a.label = format("Short data burst (%.0f ms), format not recognised", onSeconds * 1000.0);
        } else if (a.snrDb < 12.0 && a.ctcssHz == 0.0) {
            a.kind = Kind::Unknown;
            a.confidence = 25;
            a.label = "Weak signal: not enough to tell what it is";
        } else if (a.deviationRmsHz > 250.0) {
            a.kind = Kind::AnalogFm;
            a.confidence = a.ctcssHz > 0.0 ? 85 : 65;
            a.label = a.deviationPeakHz > 5500.0 ? "Analog FM voice (wide)" : "Analog FM voice";
        } else {
            a.kind = Kind::Unknown;
            a.confidence = 20;
            a.label = "Unidentified signal";
        }
        if (a.ctcssHz > 0.0 && (a.kind == Kind::AnalogFm || a.kind == Kind::FmTone))
            a.label += format(", CTCSS %.1f Hz", a.ctcssHz);
    }

    ev.push_back(format("Occupied bandwidth %.1f kHz, centred %+.0f Hz from the slice",
                        a.bandwidthHz / 1000.0, a.centreHz));
    if (a.kind != Kind::Carrier)
        ev.push_back(format("FM deviation %.2f kHz rms, %.2f kHz peak; %d deviation level%s",
                            a.deviationRmsHz / 1000.0, a.deviationPeakHz / 1000.0, a.fskLevels,
                            a.fskLevels == 1 ? "" : "s"));
    if (a.kind != Kind::Carrier && a.kind != Kind::Dmr && a.kind != Kind::Fusion)
        ev.push_back(lineText());
    if (a.kind != Kind::Carrier && a.kind != Kind::Dmr && a.kind != Kind::Fusion)
        ev.push_back(format("Audio: strongest %.0f Hz (%.0f%%); 1200/2200 Hz tones hold %.0f%%; envelope varies %.0f%%",
                            a.toneHz, toneShare * 100.0, afskShare * 100.0, envCv * 100.0));
    if (a.ctcssHz > 0.0)
        ev.push_back(format("CTCSS tone %.1f Hz", a.ctcssHz));
    if (b.dmrSyncs == 1 && a.kind != Kind::Dmr)
        ev.push_back("One DMR sync pattern (not enough to call it DMR)");
    ev.push_back(format("%.1f s of signal, %.0f dB over the noise floor (peak %.0f dB)", onSeconds, a.snrDb, b.peakDb));
    return a;
}

// ---------------------------------------------------------------------------------

struct Classifier::Protocols {
    std::unique_ptr<dmr::IqReceiver> dmr;
    std::unique_ptr<ysf::IqReceiver> ysf;
    dmr::RxStats dmr0;
    ysf::RxStats ysf0;
    std::string dmrText;
    std::string ysfText;

    explicit Protocols(double rate)
    {
        dmr::IqReceiver::Callbacks dc;
        dc.call = [this](const dmr::CallEvent& e) {
            std::string t = format("TS%d CC%d", e.slot + 1, e.colorCode);
            if (e.hasLc)
                t += format(" %s from %u to %s%u", e.lc.group() ? "group call" : "private call",
                            static_cast<unsigned>(e.lc.src), e.lc.group() ? "TG " : "",
                            static_cast<unsigned>(e.lc.dst));
            if (e.encrypted)
                t += " (encrypted)";
            if (e.hasLc || dmrText.empty())
                dmrText = t;
        };
        dmr = std::make_unique<dmr::IqReceiver>(rate, std::move(dc));
        ysf::IqReceiver::Callbacks yc;
        yc.call = [this](const ysf::CallEvent& e) {
            std::string t = e.info.source.empty() ? std::string("(callsign not received)") : e.info.source;
            if (!e.info.destination.empty())
                t += " to " + e.info.destination;
            if (!e.info.downlink.empty())
                t += " via " + e.info.downlink;
            t += format(", DG-ID %d", e.info.dgid);
            ysfText = t;
        };
        ysf = std::make_unique<ysf::IqReceiver>(rate, std::move(yc));
    }

    void snapshot()
    {
        dmr0 = dmr->stats();
        ysf0 = ysf->stats();
        dmrText.clear();
        ysfText.clear();
    }
};

Classifier::Classifier(double inputRateHz, Callbacks callbacks)
    : m_inputRate(inputRateHz)
    , m_decimation(std::max(1, static_cast<int>(std::lround(inputRateHz / kBaseTargetHz))))
    , m_baseRate(inputRateHz / std::max(1, static_cast<int>(std::lround(inputRateHz / kBaseTargetHz))))
    , m_callbacks(std::move(callbacks))
    , m_blockLength(std::max(1, static_cast<int>(std::lround(m_baseRate * kBlockSeconds))))
{
    // Blackman-windowed sinc channel filter at the input rate.
    const int taps = m_decimation * 32 + 1;
    m_taps.resize(taps);
    const double fc = kChannelCutoffHz / m_inputRate;
    double sum = 0.0;
    for (int i = 0; i < taps; ++i) {
        const double t = i - (taps - 1) / 2.0;
        const double sinc = t == 0.0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * t) / (kPi * t);
        const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * i / (taps - 1)) + 0.08 * std::cos(4.0 * kPi * i / (taps - 1));
        m_taps[i] = static_cast<float>(sinc * w);
        sum += m_taps[i];
    }
    for (float& t : m_taps)
        t = static_cast<float>(t / sum);
    m_history.assign(2 * m_taps.size(), {});
    m_blockHistory.assign(kHistoryBlocks, 0.0);
    m_preroll.assign(static_cast<std::size_t>(m_baseRate * kPrerollSeconds), {});
    m_protocols = std::make_unique<Protocols>(inputRateHz);
}

Classifier::~Classifier() = default;

double Classifier::channelPowerDb() const noexcept
{
    return 10.0 * std::log10(std::max(m_lastPower, 1e-20));
}

void Classifier::process(const std::complex<float>* iq, std::size_t count, double offsetHz)
{
    m_protocols->dmr->process(iq, count, offsetHz);
    m_protocols->ysf->process(iq, count, offsetHz);

    const double step = -2.0 * kPi * offsetHz / m_inputRate;
    const std::size_t taps = m_taps.size();
    for (std::size_t i = 0; i < count; ++i) {
        const std::complex<float> rot(static_cast<float>(std::cos(m_ncoPhase)), static_cast<float>(std::sin(m_ncoPhase)));
        m_ncoPhase += step;
        if (m_ncoPhase > kPi) m_ncoPhase -= 2.0 * kPi;
        else if (m_ncoPhase < -kPi) m_ncoPhase += 2.0 * kPi;
        const std::complex<float> x = iq[i] * rot;
        m_history[m_historyPos] = x;
        m_history[m_historyPos + taps] = x;
        m_historyPos = (m_historyPos + 1) % taps;
        if (++m_decimPhase < m_decimation)
            continue;
        m_decimPhase = 0;
        std::complex<float> acc{};
        const std::complex<float>* h = &m_history[m_historyPos];   // oldest first
        for (std::size_t k = 0; k < taps; ++k)
            acc += h[k] * m_taps[k];
        onBaseband(acc);
    }
}

void Classifier::onBaseband(std::complex<float> z)
{
    ++m_samplesSeen;
    m_preroll[m_prerollPos] = z;
    m_prerollPos = (m_prerollPos + 1) % m_preroll.size();
    if (m_inBurst && m_burst.size() < static_cast<std::size_t>(m_baseRate * kMaxBurstSeconds))
        m_burst.push_back(z);
    m_blockSum += std::norm(z);
    if (++m_blockCount >= m_blockLength) {
        const double p = m_blockSum / m_blockCount;
        m_blockSum = 0.0;
        m_blockCount = 0;
        onBlock(p);
    }
}

double Classifier::floorPower() const
{
    const std::size_t have = std::min<std::size_t>(m_blocksSeen, m_blockHistory.size());
    std::vector<double> v(m_blockHistory.begin(), m_blockHistory.begin() + static_cast<std::ptrdiff_t>(have));
    const std::size_t k = have / 5;   // 20th percentile
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return std::max(v[k], 1e-20);
}

void Classifier::onBlock(double power)
{
    m_lastPower = std::max(power, 1e-20);
    if (!m_inBurst) {
        m_blockHistory[m_blockHistoryPos] = m_lastPower;
        m_blockHistoryPos = (m_blockHistoryPos + 1) % m_blockHistory.size();
        ++m_blocksSeen;
        if (m_blocksSeen >= static_cast<std::size_t>(kWarmupBlocks) && (m_floor == 0.0 || m_blocksSeen % 50 == 0))
            m_floor = floorPower();
    }

    const double overDb = m_floor > 0.0 ? 10.0 * std::log10(m_lastPower / m_floor) : 0.0;
    if (++m_levelTick >= 10 && m_callbacks.level) {
        m_levelTick = 0;
        Level l;
        l.powerDb = channelPowerDb();
        l.floorDb = m_floor > 0.0 ? 10.0 * std::log10(m_floor) : -200.0;
        l.signal = m_inBurst;
        l.signalSeconds = m_inBurst ? static_cast<double>(m_samplesSeen) / m_baseRate - m_burstStart : 0.0;
        m_callbacks.level(l);
    }
    if (m_floor <= 0.0)
        return;

    if (!m_inBurst) {
        m_above = overDb > kTriggerDb ? m_above + 1 : 0;
        if (m_above >= kTriggerBlocks) {
            beginBurst();
            m_burstPeak = overDb;
        }
        return;
    }

    ++m_burstBlocks;
    m_burstPeak = std::max(m_burstPeak, overDb);
    m_below = overDb < kReleaseDb ? m_below + 1 : 0;
    const double onFor = static_cast<double>(m_samplesSeen) / m_baseRate - m_burstStart;
    if (m_below >= kReleaseBlocks) {
        // Drop the quiet tail that ended it.
        const std::size_t tail = static_cast<std::size_t>(m_below) * static_cast<std::size_t>(m_blockLength);
        if (m_burst.size() > tail + static_cast<std::size_t>(m_blockLength))
            m_burst.resize(m_burst.size() - tail);
        emitBurst(false);
        m_inBurst = false;
        m_above = 0;
        return;
    }
    if (!m_earlySent && onFor >= kEarlySeconds) {
        m_earlySent = true;
        emitBurst(true);
    }
    if (m_burst.size() >= static_cast<std::size_t>(m_baseRate * kMaxBurstSeconds)) {
        // Still on: report this stretch, keep its second half so the final
        // analysis (when it drops) always has a few seconds to work with.
        emitBurst(true);
        m_burst.erase(m_burst.begin(), m_burst.begin() + static_cast<std::ptrdiff_t>(m_burst.size() / 2));
    }
}

void Classifier::beginBurst()
{
    m_inBurst = true;
    m_below = 0;
    m_burstBlocks = 0;
    m_earlySent = false;
    m_burst.clear();
    m_burst.reserve(static_cast<std::size_t>(m_baseRate * kMaxBurstSeconds));
    for (std::size_t i = 0; i < m_preroll.size(); ++i)
        m_burst.push_back(m_preroll[(m_prerollPos + i) % m_preroll.size()]);
    m_burstStart = static_cast<double>(m_samplesSeen) / m_baseRate
        - kTriggerBlocks * kBlockSeconds;
    // The protocol receivers see the signal a little later than the trigger;
    // their counts from now on belong to this burst.
    m_protocols->snapshot();
}

void Classifier::emitBurst(bool ongoing)
{
    if (!m_callbacks.burst)
        return;
    Burst b;
    b.baseband = m_burst;
    b.rateHz = m_baseRate;
    b.floorPower = m_floor;
    b.startSeconds = m_burstStart;
    b.durationSeconds = static_cast<double>(m_samplesSeen) / m_baseRate - m_burstStart
        - (ongoing ? 0.0 : m_below * kBlockSeconds);
    b.peakDb = m_burstPeak;
    b.ongoing = ongoing;
    const auto& p = *m_protocols;
    b.dmrSyncs = static_cast<int>(p.dmr->stats().syncs - p.dmr0.syncs);
    b.dmrVoiceBursts = static_cast<int>(p.dmr->stats().voiceBursts - p.dmr0.voiceBursts);
    b.dmrText = p.dmrText;
    b.ysfFichOk = static_cast<int>(p.ysf->stats().fichOk - p.ysf0.fichOk);
    b.ysfVoiceFrames = static_cast<int>(p.ysf->stats().voiceFrames - p.ysf0.voiceFrames);
    b.ysfText = p.ysfText;
    m_callbacks.burst(std::move(b));
}

} // namespace AetherSDR::sigid
