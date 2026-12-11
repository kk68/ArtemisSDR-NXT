// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ysf/YsfIqReceiver.h"

#include <cmath>
#include <cstring>

namespace AetherSDR::ysf {

namespace {

// YSF deviation is about +/-2.7 kHz outer (MMDVM's levels), so the +3 to -3
// spread is nominally ~5.4 kHz; accept a wide range of radios and offsets.
constexpr double kMinSpreadHz = 1500.0;
constexpr double kMaxSpreadHz = 9000.0;
constexpr double kAcquireQuality = 0.20;
constexpr double kTrackQuality = 0.35;
constexpr int kTrackWindow = 3;              // samples either side of the prediction
constexpr int kUnlockFrames = 3;             // 300 ms with neither sync nor FICH
constexpr int kCallTimeoutFrames = 3;        // 300 ms without a frame of the call
constexpr std::size_t kMaxPending = 8;
constexpr int kSyncEndSymbol = kSyncSymbols - 1;

struct SyncLevels {
    std::int8_t s[kSyncSymbols]{};
    SyncLevels()
    {
        for (int i = 0; i < kSyncSymbols; ++i) {
            const unsigned dibit = static_cast<unsigned>((kSyncWord >> (38 - 2 * i)) & 3u);
            s[i] = static_cast<std::int8_t>(dibit == 1u ? 3 : dibit == 0u ? 1 : dibit == 2u ? -1 : -3);
        }
    }
};
const SyncLevels& syncLevels()
{
    static const SyncLevels levels;
    return levels;
}

void symbolToDibit(int symbol, std::uint8_t& b0, std::uint8_t& b1)
{
    switch (symbol) {
    case 3: b0 = 0; b1 = 1; break;
    case 1: b0 = 0; b1 = 0; break;
    case -1: b0 = 1; b1 = 0; break;
    default: b0 = 1; b1 = 1; break;
    }
}

} // namespace

IqReceiver::IqReceiver(double inputRateHz, Callbacks callbacks)
    : m_fe(inputRateHz)
    , m_sps(m_fe.sps())
    , m_callbacks(std::move(callbacks))
{
    reset();
}

void IqReceiver::reset()
{
    m_fe.reset();
    m_pending.clear();
    m_haveCandidate = false;
    m_locked = false;
    m_polarity = 1;
    m_badFrames = 0;
    m_call = Call{};
    m_status = ChannelStatus{};
}

void IqReceiver::process(const std::complex<float>* iq, std::size_t count, double offsetHz)
{
    m_fe.process(iq, count, offsetHz, [this] { onSample(); });
}

std::int64_t IqReceiver::frameEnd(std::int64_t syncEnd) const
{
    return syncEnd + static_cast<std::int64_t>(std::ceil((kFrameSymbols - 1 - kSyncEndSymbol) * m_sps));
}

// Least-squares fit of the 20 sync symbols to center + unit * level.
bool IqReceiver::fitSync(std::int64_t at, int polarity, SyncFit& fit) const
{
    const std::int64_t first = at - std::llround((kSyncSymbols - 1) * m_sps);
    if (first < 0 || at >= m_fe.written())
        return false;
    const auto& lv = syncLevels().s;
    double x[kSyncSymbols];
    double sx = 0.0, ss = 0.0, sxs = 0.0, sss = 0.0;
    for (int i = 0; i < kSyncSymbols; ++i) {
        x[i] = polarity * m_fe.at(at - std::llround((kSyncSymbols - 1 - i) * m_sps));
        sx += x[i];
        ss += lv[i];
        sxs += x[i] * lv[i];
        sss += lv[i] * lv[i];
    }
    const double n = kSyncSymbols;
    const double unit = (sxs - sx * ss / n) / (sss - ss * ss / n);
    const double spread = 6.0 * unit;
    if (spread < kMinSpreadHz || spread > kMaxSpreadHz)
        return false;
    const double center = (sx - unit * ss) / n;
    double resid = 0.0;
    for (int i = 0; i < kSyncSymbols; ++i) {
        const double e = x[i] - (center + unit * lv[i]);
        resid += e * e;
    }
    fit.quality = std::sqrt(resid / n) / spread;
    fit.center = center;
    fit.unit = unit;
    fit.at = at;
    return true;
}

bool IqReceiver::bestSyncAt(std::int64_t from, std::int64_t to, int polarity, double maxQuality,
                            SyncFit& best) const
{
    bool found = false;
    for (std::int64_t at = from; at <= to; ++at) {
        SyncFit fit;
        if (fitSync(at, polarity, fit) && fit.quality < maxQuality && (!found || fit.quality < best.quality)) {
            best = fit;
            found = true;
        }
    }
    return found;
}

bool IqReceiver::readFrame(std::int64_t syncEnd, const SyncFit& levels, int polarity,
                           std::uint8_t frame[kFrameBytes], Fich& fich) const
{
    std::memset(frame, 0, kFrameBytes);
    for (int k = 0; k < kFrameSymbols; ++k) {
        const std::int64_t at = syncEnd + std::llround((k - kSyncEndSymbol) * m_sps);
        const double z = (polarity * m_fe.at(at) - levels.center) / levels.unit;
        const int s = z > 2.0 ? 3 : z > 0.0 ? 1 : z > -2.0 ? -1 : -3;
        std::uint8_t b0, b1;
        symbolToDibit(s, b0, b1);
        setBit(frame, 2 * k, b0 != 0);
        setBit(frame, 2 * k + 1, b1 != 0);
    }
    return decodeFich(frame, fich);
}

void IqReceiver::onSample()
{
    if (!m_locked) {
        search();
        return;
    }
    while (m_locked && m_fe.written() - 1 >= frameEnd(std::llround(m_nextSync)) + kTrackWindow)
        processFrame(std::llround(m_nextSync));
}

void IqReceiver::search()
{
    const std::int64_t at = m_fe.written() - 1;
    // Either polarity: the sync's pattern says which way up the signal is.
    for (int polarity : {1, -1}) {
        SyncFit fit;
        if (bestSyncAt(at, at, polarity, kAcquireQuality, fit)
            && (!m_haveCandidate || fit.quality < m_candidate.fit.quality)) {
            m_candidate = Pending{fit, polarity};
            m_haveCandidate = true;
        }
    }
    if (m_haveCandidate && at - m_candidate.fit.at >= static_cast<std::int64_t>(m_sps)) {
        m_haveCandidate = false;
        if (m_pending.size() >= kMaxPending)
            m_pending.pop_front();
        m_pending.push_back(m_candidate);
    }
    // A sync is only believed once the FICH after it checks out.
    while (!m_pending.empty() && at >= frameEnd(m_pending.front().fit.at)) {
        const Pending p = m_pending.front();
        m_pending.pop_front();
        std::uint8_t frame[kFrameBytes];
        Fich fich;
        if (!readFrame(p.fit.at, p.fit, p.polarity, frame, fich)) {
            ++m_stats.fichBad;
            continue;
        }
        m_pending.clear();
        m_locked = true;
        m_polarity = p.polarity;
        m_levels = p.fit;
        m_badFrames = 0;
        m_nextSync = static_cast<double>(p.fit.at) + kFrameSymbols * m_sps;
        ++m_stats.locks;
        ++m_stats.syncs;
        ++m_stats.frames;
        ++m_stats.fichOk;
        setStatus(true, fich.dgid);
        handleFrame(frame, fich);
        return;
    }
}

void IqReceiver::processFrame(std::int64_t predicted)
{
    const double frameSamples = kFrameSymbols * m_sps;
    SyncFit fit;
    std::int64_t t = predicted;
    const bool haveSync = bestSyncAt(predicted - kTrackWindow, predicted + kTrackWindow, m_polarity,
                                     kTrackQuality, fit);
    if (haveSync) {
        t = fit.at;
        m_levels.center = 0.3 * m_levels.center + 0.7 * fit.center;
        m_levels.unit = 0.3 * m_levels.unit + 0.7 * fit.unit;
        ++m_stats.syncs;
    }
    m_nextSync = static_cast<double>(t) + frameSamples;
    ++m_stats.frames;

    std::uint8_t frame[kFrameBytes];
    Fich fich;
    if (readFrame(t, m_levels, m_polarity, frame, fich)) {
        ++m_stats.fichOk;
        m_badFrames = 0;
        setStatus(true, fich.dgid);
        handleFrame(frame, fich);
        return;
    }
    ++m_stats.fichBad;
    if (m_call.active && ++m_call.missed > kCallTimeoutFrames)
        endCall(false);
    if (!haveSync && ++m_badFrames >= kUnlockFrames)
        unlock();
}

void IqReceiver::unlock()
{
    if (m_call.active)
        endCall(false);
    m_locked = false;
    m_haveCandidate = false;
    m_pending.clear();
    setStatus(false, m_status.dgid);
}

void IqReceiver::handleFrame(const std::uint8_t* frame, const Fich& fich)
{
    auto fill = [](std::string& field, const std::uint8_t* p) {
        const std::string text = callsignText(p);
        if (text.empty() || field == text)
            return false;
        field = text;
        return true;
    };
    auto noteMode = [&](CallInfo& info) {
        info.dataType = fich.dt;
        info.callMode = fich.cm;
        info.dgid = fich.dgid;
        info.repeater = fich.mr != 0;
    };

    if (fich.fi == FiTest)
        return;

    if (fich.fi == FiHeader || fich.fi == FiTerminator) {
        std::uint8_t csd1[20], csd2[20];
        const bool ok1 = decodeDataChannel(frame, 0, csd1);
        const bool ok2 = decodeDataChannel(frame, 1, csd2);
        if (fich.fi == FiHeader) {
            ++m_stats.headers;
            CallInfo info;
            noteMode(info);
            if (ok1) {
                info.destination = callsignText(csd1);
                info.source = callsignText(csd1 + 10);
            }
            if (ok2) {
                info.downlink = callsignText(csd2);
                info.uplink = callsignText(csd2 + 10);
            }
            // Radios send the header more than once: same call, same talker.
            if (m_call.active && (!ok1 || info.source == m_call.info.source || m_call.info.source.empty())) {
                m_call.missed = 0;
                bool changed = false;
                if (ok1) {
                    changed |= fill(m_call.info.destination, csd1);
                    changed |= fill(m_call.info.source, csd1 + 10);
                }
                if (ok2) {
                    changed |= fill(m_call.info.downlink, csd2);
                    changed |= fill(m_call.info.uplink, csd2 + 10);
                }
                if (changed)
                    emitCall(CallEvent::Kind::Update);
                return;
            }
            if (m_call.active)
                endCall(false);
            m_call = Call{};
            m_call.active = true;
            m_call.info = info;
            ++m_stats.calls;
            emitCall(CallEvent::Kind::Start, false, true);
            return;
        }
        ++m_stats.terminators;
        if (!m_call.active)
            return;
        if (ok1 && m_call.info.source.empty()) {
            fill(m_call.info.destination, csd1);
            fill(m_call.info.source, csd1 + 10);
        }
        endCall(true);
        return;
    }

    // Communications frame.
    if (!m_call.active) {
        m_call = Call{};
        m_call.active = true;
        noteMode(m_call.info);
        ++m_stats.calls;
        emitCall(CallEvent::Kind::Start);
    }
    m_call.missed = 0;
    ++m_call.frames;
    bool changed = false;
    if (m_call.info.dataType != fich.dt || m_call.info.dgid != fich.dgid) {
        noteMode(m_call.info);
        changed = true;
    }

    switch (fich.dt) {
    case DtVdMode2: {
        std::uint8_t dch[10];
        if (decodeVd2Data(frame, dch)) {
            ++m_stats.dataChannels;
            switch (fich.fn) {
            case 0: changed |= fill(m_call.info.destination, dch); break;
            case 1: changed |= fill(m_call.info.source, dch); break;
            case 2: changed |= fill(m_call.info.downlink, dch); break;
            case 3: changed |= fill(m_call.info.uplink, dch); break;
            default: break;
            }
        }
        for (int block = 0; block < 5; ++block) {
            std::uint8_t ambe[7];
            decodeVd2Voice(frame, block, ambe);
            ++m_stats.voiceFrames;
            if (m_callbacks.voice)
                m_callbacks.voice(ambe);
        }
        break;
    }
    case DtVdMode1:
    case DtDataFr: {
        std::uint8_t csd[20];
        if (fich.fn == 0 && decodeDataChannel(frame, 0, csd)) {
            ++m_stats.dataChannels;
            changed |= fill(m_call.info.destination, csd);
            changed |= fill(m_call.info.source, csd + 10);
        }
        if (fich.dt == DtDataFr && fich.fn == 0 && decodeDataChannel(frame, 1, csd)) {
            changed |= fill(m_call.info.downlink, csd);
            changed |= fill(m_call.info.uplink, csd + 10);
        }
        break;
    }
    default:   // Voice FR (VW): IMBE voice, not decoded here yet
        break;
    }
    if (changed)
        emitCall(CallEvent::Kind::Update);
}

void IqReceiver::endCall(bool terminated)
{
    if (!m_call.active)
        return;
    emitCall(CallEvent::Kind::End, terminated);
    m_call = Call{};
}

void IqReceiver::emitCall(CallEvent::Kind kind, bool terminated, bool fromHeader)
{
    if (!m_callbacks.call)
        return;
    CallEvent e;
    e.kind = kind;
    e.info = m_call.info;
    e.frames = m_call.frames;
    e.terminated = terminated;
    e.fromHeader = fromHeader;
    m_callbacks.call(e);
}

void IqReceiver::setStatus(bool locked, int dgid)
{
    const bool inverted = m_polarity < 0;
    if (m_status.locked == locked && m_status.inverted == inverted && m_status.dgid == dgid)
        return;
    m_status.locked = locked;
    m_status.inverted = inverted;
    m_status.dgid = dgid;
    if (m_callbacks.status)
        m_callbacks.status(m_status);
}

} // namespace AetherSDR::ysf
