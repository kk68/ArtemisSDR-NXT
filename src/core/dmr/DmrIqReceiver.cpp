// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/dmr/DmrIqReceiver.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace AetherSDR::dmr {

namespace {

constexpr double kMinLevelSpreadHz = 1200.0;   // +3 to -3 is nominally 3888 Hz
constexpr double kMaxLevelSpreadHz = 9000.0;
constexpr double kAcquireQuality = 0.18;
constexpr double kTrackQuality = 0.30;
constexpr int kTrackWindow = 3;                // samples either side of the prediction
constexpr int kUnlockBursts = 16;              // ~480 ms without any sync
constexpr int kCallTimeoutBursts = 8;          // ~240 ms without voice on a slot
constexpr int kCcConfirmReads = 3;             // same colour code this many times before it shows
constexpr int kCallConfirmEmbs = 2;            // valid EMBs after a voice sync before a call opens
constexpr int kRelockAfterBursts = 3;          // no sync this long: look for another station's timing
constexpr int kSyncEndSymbol = kSyncFirstSymbol + kSyncSymbols - 1;   // 77

struct SyncSigns {
    std::int8_t s[static_cast<int>(SyncKind::Count)][kSyncSymbols]{};
    SyncSigns()
    {
        for (int k = 0; k < static_cast<int>(SyncKind::Count); ++k) {
            const std::uint64_t w = syncWord(static_cast<SyncKind>(k));
            for (int i = 0; i < kSyncSymbols; ++i) {
                const unsigned dibit = static_cast<unsigned>((w >> (46 - 2 * i)) & 3u);
                s[k][i] = dibit == 1u ? 1 : -1;   // 01 = +3, 11 = -3
            }
        }
    }
};
const SyncSigns& syncSigns()
{
    static const SyncSigns signs;
    return signs;
}

} // namespace

IqReceiver::IqReceiver(double inputRateHz, Callbacks callbacks)
    : m_fe(inputRateHz)
    , m_sps(m_fe.sps())
    , m_callbacks(std::move(callbacks))
{
    reset();
}

IqReceiver::~IqReceiver() = default;

void IqReceiver::reset()
{
    m_fe.reset();
    m_haveCandidate = false;
    m_locked = false;
    m_burstsWithoutSync = 0;
    m_slotPhase = 0;
    m_burstNumber = 0;
    m_slotVotes = 0;
    m_polarity = 1;
    m_polarityVotes = 0;
    m_polarityKnown = false;
    m_repeater = false;
    m_slots[0] = Slot{};
    m_slots[1] = Slot{};
    m_status = ChannelStatus{};
}

void IqReceiver::process(const std::complex<float>* iq, std::size_t count, double offsetHz)
{
    m_fe.process(iq, count, offsetHz, [this] { onSample(); });
}

float IqReceiver::sampleAt(std::int64_t index) const
{
    return m_fe.at(index) * static_cast<float>(m_polarity);
}

std::int64_t IqReceiver::symbolSample(std::int64_t syncEnd, int symbol) const
{
    return syncEnd + std::llround((symbol - kSyncEndSymbol) * m_sps);
}

void IqReceiver::onSample()
{
    if (!m_locked) {
        search();
        return;
    }
    // Another station (a second site on the channel, or the same one after a
    // fade) has its own burst timing: when the tracked timing has gone quiet,
    // keep searching and move to a clean sync found elsewhere.
    if (m_burstsWithoutSync >= kRelockAfterBursts) {
        search();
        if (!m_locked || m_burstsWithoutSync == 0)
            return;
    }
    const auto after = static_cast<std::int64_t>(std::ceil((kBurstSymbols - 1 - kSyncEndSymbol) * m_sps))
        + kTrackWindow;
    while (m_locked && m_fe.written() - 1 >= std::llround(m_nextSync) + after)
        processBurst(std::llround(m_nextSync));
}

bool IqReceiver::fitSync(std::int64_t at, SyncKind kind, SyncFit& fit) const
{
    const std::int64_t first = at - std::llround((kSyncSymbols - 1) * m_sps);
    if (first < 0 || at >= m_fe.written())
        return false;
    const auto& signs = syncSigns().s[static_cast<int>(kind)];
    double x[kSyncSymbols];
    double sumP = 0.0, sumN = 0.0;
    int nP = 0, nN = 0;
    for (int i = 0; i < kSyncSymbols; ++i) {
        x[i] = sampleAt(at - std::llround((kSyncSymbols - 1 - i) * m_sps));
        if (signs[i] > 0) { sumP += x[i]; ++nP; }
        else { sumN += x[i]; ++nN; }
    }
    const double high = sumP / nP;
    const double low = sumN / nN;
    const double spread = high - low;
    if (spread < kMinLevelSpreadHz || spread > kMaxLevelSpreadHz)
        return false;
    double resid = 0.0;
    for (int i = 0; i < kSyncSymbols; ++i) {
        const double e = x[i] - (signs[i] > 0 ? high : low);
        resid += e * e;
    }
    fit.kind = kind;
    fit.quality = std::sqrt(resid / kSyncSymbols) / spread;
    fit.high = high;
    fit.low = low;
    fit.at = at;
    return true;
}

bool IqReceiver::bestSyncAt(std::int64_t from, std::int64_t to, double maxQuality, SyncFit& best) const
{
    bool found = false;
    for (std::int64_t at = from; at <= to; ++at) {
        for (int k = 0; k < static_cast<int>(SyncKind::Count); ++k) {
            SyncFit fit;
            if (fitSync(at, static_cast<SyncKind>(k), fit) && fit.quality < maxQuality
                && (!found || fit.quality < best.quality)) {
                best = fit;
                found = true;
            }
        }
    }
    return found;
}

void IqReceiver::search()
{
    const std::int64_t at = m_fe.written() - 1;
    SyncFit best;
    if (bestSyncAt(at, at, kAcquireQuality, best)
        && (!m_haveCandidate || best.quality < m_candidate.quality)) {
        m_candidate = best;
        m_haveCandidate = true;
    }
    if (m_haveCandidate && at - m_candidate.at >= static_cast<std::int64_t>(m_sps)) {
        m_haveCandidate = false;
        lockOn(m_candidate);
    }
}

void IqReceiver::lockOn(const SyncFit& fit)
{
    m_locked = true;
    m_nextSync = static_cast<double>(fit.at);
    m_high = fit.high;
    m_low = fit.low;
    m_burstsWithoutSync = 0;
    m_burstNumber = 0;
    m_slotPhase = 0;
    m_slotVotes = 0;
    m_repeater = syncFromRepeater(fit.kind);
    ++m_stats.locks;
    setStatus(true, m_repeater, m_status.colorCode);
}

void IqReceiver::unlock()
{
    m_locked = false;
    m_haveCandidate = false;
    for (int s = 0; s < 2; ++s) {
        if (m_slots[s].active)
            endCall(m_slots[s], s, false);
    }
    setStatus(false, false, -1);
}

void IqReceiver::processBurst(std::int64_t predicted)
{
    const double burstSamples = kSlotSymbols * m_sps;
    std::int64_t t = predicted;
    SyncFit fit;
    const bool haveSync = bestSyncAt(predicted - kTrackWindow, predicted + kTrackWindow,
                                     kTrackQuality, fit);
    if (haveSync) {
        t = fit.at;
        m_high = 0.3 * m_high + 0.7 * fit.high;
        m_low = 0.3 * m_low + 0.7 * fit.low;
        m_burstsWithoutSync = 0;
        m_nextSync = static_cast<double>(t) + burstSamples;
        ++m_stats.syncs;
        if (syncFromRepeater(fit.kind))
            m_repeater = true;
    } else {
        m_nextSync += burstSamples;
        if (++m_burstsWithoutSync > kUnlockBursts) {
            unlock();
            return;
        }
    }
    ++m_stats.bursts;

    // 4FSK decisions against the levels measured on the sync words.
    const double center = 0.5 * (m_high + m_low);
    const double unit = (m_high - m_low) / 6.0;
    auto symbolBits = [&](int symbol, std::uint8_t* out) {
        const double z = (sampleAt(symbolSample(t, symbol)) - center) / unit;
        const int s = z > 2.0 ? 3 : z > 0.0 ? 1 : z > -2.0 ? -1 : -3;
        symbolToDibit(s, out[0], out[1]);
    };
    std::uint8_t bits[kBurstBits];
    for (int k = 0; k < kBurstSymbols; ++k)
        symbolBits(k, bits + 2 * k);
    std::uint8_t cach[2 * kCachSymbols];
    for (int k = 0; k < kCachSymbols; ++k)
        symbolBits(k - kCachSymbols, cach + 2 * k);

    // Polarity: an inverted data burst looks like a voice sync (and the other
    // way round). Valid slot types decide which reading is right.
    if (haveSync) {
        std::uint8_t info = 0;
        if (!syncIsVoice(fit.kind)) {
            const int d = golay2087Decode(burstSlotTypeBits(bits), info);
            if (d >= 0 && d <= 1) {
                m_polarityVotes = 0;
                m_polarityKnown = true;
            }
        } else {
            std::uint8_t flipped[kBurstBits];
            for (int i = 0; i < kBurstBits; ++i)
                flipped[i] = (i & 1) ? bits[i] : static_cast<std::uint8_t>(bits[i] ^ 1u);
            const int d = golay2087Decode(burstSlotTypeBits(flipped), info);
            if (d >= 0 && d <= 1 && ++m_polarityVotes >= 3) {
                m_polarity = -m_polarity;
                m_polarityVotes = 0;
                m_polarityKnown = false;
                const double high = m_high;
                m_high = -m_low;
                m_low = -high;
                setStatus(true, m_repeater, m_status.colorCode);
                return;   // the next burst is read the right way up
            }
        }
    }

    // Time slot: direct-mode syncs name it; a repeater's CACH carries the TC
    // bit (TACT bit 1, CACH bit 4). Otherwise bursts simply alternate.
    int slot = static_cast<int>((m_burstNumber + m_slotPhase) & 1);
    const int direct = haveSync ? syncDirectSlot(fit.kind) : -1;
    if (direct >= 0) {
        if (direct != slot) {
            m_slotPhase ^= 1;
            slot = direct;
        }
        m_slotVotes = 0;
    } else if (m_repeater) {
        if (cach[4] != slot) {
            if (++m_slotVotes >= 2) {
                m_slotPhase ^= 1;
                slot ^= 1;
                m_slotVotes = 0;
            }
        } else {
            m_slotVotes = 0;
        }
    }
    ++m_burstNumber;

    handleBurst(slot, bits, haveSync, fit.kind, haveSync ? fit.quality : 1.0, t);

    // Calls whose voice stopped without a terminator.
    const auto timeout = static_cast<std::int64_t>(kCallTimeoutBursts * burstSamples);
    for (int s = 0; s < 2; ++s) {
        if (m_slots[s].active && t - m_slots[s].lastActivity > timeout)
            endCall(m_slots[s], s, false);
        if (m_slots[s].pending && t - m_slots[s].pendingAt > timeout)
            m_slots[s] = Slot{};
    }
}

void IqReceiver::noteColorCode(int cc)
{
    if (cc == m_ccCandidate) {
        ++m_ccCandidateCount;
    } else {
        m_ccCandidate = cc;
        m_ccCandidateCount = 1;
    }
    if (m_ccCandidateCount >= kCcConfirmReads)
        setStatus(true, m_repeater, cc);
}

void IqReceiver::handleBurst(int slot, const std::uint8_t* bits, bool haveSync, SyncKind kind,
                             double syncQuality, std::int64_t at)
{
    Slot& s = m_slots[slot];

    if (haveSync && !syncIsVoice(kind)) {
        ++m_stats.dataBursts;
        std::uint8_t info = 0;
        // Golay(20,8) corrects 3 errors, but at three it often picks the
        // wrong word on a weak signal: trust only near-clean slot types.
        const int slotTypeErrors = golay2087Decode(burstSlotTypeBits(bits), info);
        if (slotTypeErrors < 0 || slotTypeErrors > 1)
            return;
        const int cc = info >> 4;
        const int dt = info & 0x0F;
        noteColorCode(cc);
        std::uint8_t payload[196];
        burstPayload196(bits, payload);
        LinkControl lc;
        switch (dt) {
        case DtVoiceLcHeader:
            if (!decodeFullLc(payload, kVoiceLcHeaderMask, lc) || !lc.voice())
                return;
            ++m_stats.headers;
            if (s.active && s.hasLc && s.lc == lc) {
                s.lastActivity = at;
                return;
            }
            if (s.active)
                endCall(s, slot, false);
            startCall(s, slot, at);
            s.lc = lc;
            s.hasLc = true;
            s.encrypted = lc.privacy();
            s.colorCode = cc;
            emitCall(s, slot, CallEvent::Kind::Start);
            return;
        case DtPiHeader:
            if (s.active && !s.encrypted) {
                s.encrypted = true;
                s.lastActivity = at;
                emitCall(s, slot, CallEvent::Kind::Update);
            }
            return;
        case DtTerminatorWithLc:
            ++m_stats.terminators;
            if (!s.active)
                return;
            if (decodeFullLc(payload, kTerminatorLcMask, lc) && lc.voice() && !s.hasLc) {
                s.lc = lc;
                s.hasLc = true;
            }
            endCall(s, slot, true);
            return;
        case DtIdle:
            ++m_stats.idle;
            if (s.pending)
                s = Slot{};
            if (s.active)
                endCall(s, slot, false);   // the repeater went idle on this slot
            return;
        default:
            return;
        }
    }

    std::uint8_t frames[3][9];
    auto deliverVoice = [&] {
        ++m_stats.voiceBursts;
        ++s.voiceBursts;
        s.lastActivity = at;
        burstVoiceFrames(bits, frames);
        if (s.encrypted)
            return;   // encrypted voice is never handed to a codec
        if (s.pending) {
            for (auto& f : frames) {
                if (s.pendingFrameCount < 18)
                    std::memcpy(s.pendingFrames[s.pendingFrameCount++], f, 9);
            }
            return;
        }
        if (m_callbacks.voice) {
            for (auto& f : frames)
                m_callbacks.voice(slot, f);
        }
    };

    if (haveSync) {   // voice burst A
        // Until a data burst has confirmed the polarity, a "voice sync" may be
        // an upside-down data burst: don't open a call on it. A new call also
        // needs a clean sync, not just one good enough to keep tracking.
        if (!s.active && !s.pending) {
            if (!m_polarityKnown || syncQuality > kAcquireQuality)
                return;
            s = Slot{};
            s.pending = true;
            s.pendingAt = at;
        }
        s.voiceIndex = 0;
        s.embState = 0;
        deliverVoice();
        return;
    }

    // Voice bursts B-F carry the EMB and a fragment of embedded signalling
    // where the sync would be.
    if ((!s.active && !s.pending) || s.voiceIndex < 0)
        return;
    std::uint8_t emb = 0;
    const int embErrors = qr1676Decode(burstEmbBits(bits), emb);
    const bool embOk = embErrors >= 0;
    if (s.pending) {
        // Confirm the call: B and C must both carry a near-clean EMB with
        // the same colour code. Anything else was noise.
        const int pcc = emb >> 3;
        if (embErrors < 0 || embErrors > 1 || (s.pendingCc >= 0 && pcc != s.pendingCc)) {
            s = Slot{};
            return;
        }
        s.pendingCc = pcc;
        s.voiceIndex = s.voiceIndex + 1;
        deliverVoice();
        if (++s.pendingEmbs < kCallConfirmEmbs)
            return;
        // Confirmed: open the call and hand over the frames held back.
        Slot held = s;
        startCall(s, slot, held.pendingAt);
        s.colorCode = pcc;
        s.voiceIndex = held.voiceIndex;
        s.voiceBursts = held.voiceBursts;
        s.lastActivity = at;
        noteColorCode(pcc);
        emitCall(s, slot, CallEvent::Kind::Start);
        if (m_callbacks.voice) {
            for (int i = 0; i < held.pendingFrameCount; ++i)
                m_callbacks.voice(slot, held.pendingFrames[i]);
        }
        return;
    }
    if (!embOk && s.voiceIndex >= 5) {
        s.voiceIndex = -1;   // expected burst A's sync and got neither: lost
        return;
    }
    s.voiceIndex = s.voiceIndex >= 5 ? 1 : s.voiceIndex + 1;
    deliverVoice();
    if (!embOk)
        return;

    const int cc = emb >> 3;
    const int lcss = emb & 3;
    if (embErrors <= 1 && s.colorCode != cc) {
        s.colorCode = cc;
        noteColorCode(cc);
    }
    const std::uint8_t* fragment = bits + 116;
    switch (lcss) {
    case 1:
        std::memcpy(s.emb, fragment, 32);
        s.embState = 1;
        break;
    case 3:
        if (s.embState == 1 || s.embState == 2) {
            std::memcpy(s.emb + 32 * s.embState, fragment, 32);
            ++s.embState;
        } else {
            s.embState = 0;
        }
        break;
    case 2:
        if (s.embState == 3) {
            std::memcpy(s.emb + 96, fragment, 32);
            LinkControl lc;
            if (decodeEmbeddedLc(s.emb, lc) && lc.voice()) {
                ++m_stats.embeddedLc;
                if (!s.hasLc || s.lc != lc) {
                    s.lc = lc;
                    s.hasLc = true;
                    s.encrypted = s.encrypted || lc.privacy();
                    emitCall(s, slot, CallEvent::Kind::Update);
                }
            }
        }
        s.embState = 0;
        break;
    default:
        s.embState = 0;
        break;
    }
}

void IqReceiver::startCall(Slot& s, int slot, std::int64_t at)
{
    (void)slot;
    s = Slot{};
    s.active = true;
    s.lastActivity = at;
    s.colorCode = m_status.colorCode;
    ++m_stats.calls;
}

void IqReceiver::endCall(Slot& s, int slot, bool terminated)
{
    if (!s.active)
        return;
    emitCall(s, slot, CallEvent::Kind::End, terminated);
    s = Slot{};
}

void IqReceiver::emitCall(const Slot& s, int slot, CallEvent::Kind kind, bool terminated)
{
    if (!m_callbacks.call)
        return;
    CallEvent e;
    e.kind = kind;
    e.slot = slot;
    e.colorCode = s.colorCode;
    e.hasLc = s.hasLc;
    e.lc = s.lc;
    e.voiceBursts = s.voiceBursts;
    e.terminated = terminated;
    e.encrypted = s.encrypted;
    m_callbacks.call(e);
}

void IqReceiver::setStatus(bool locked, bool repeater, int colorCode)
{
    const bool inverted = m_polarity < 0;
    if (m_status.locked == locked && m_status.repeater == repeater
        && m_status.colorCode == colorCode && m_status.inverted == inverted)
        return;
    m_status.locked = locked;
    m_status.repeater = repeater;
    m_status.colorCode = colorCode;
    m_status.inverted = inverted;
    if (m_callbacks.status)
        m_callbacks.status(m_status);
}

} // namespace AetherSDR::dmr
