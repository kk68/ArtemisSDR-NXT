// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/dstar/DStarIqReceiver.h"

#include <crdv.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace AetherSDR::dstar {

namespace {

constexpr double kBitRate = 4800.0;
constexpr double kDeviationHz = 1200.0;      // GMSK h = 0.5 at 4800 bit/s
constexpr double kTargetDemodRate = 48000.0;
constexpr double kChannelCutoffHz = 6000.0;  // JARL occupied bandwidth 6 kHz
constexpr double kVoiceTimeoutSeconds = 0.5; // carrier dropped without an end frame
constexpr double kClockGainSearch = 0.15;
constexpr double kClockGainLocked = 0.05;

std::string fieldText(const char* data, std::size_t size)
{
    std::string text(data, size);
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e)
            c = ' ';
    }
    while (!text.empty() && text.back() == ' ')
        text.pop_back();
    return text;
}

std::vector<float> designLowpass(double rate, double cutoff, int taps)
{
    std::vector<float> h(static_cast<std::size_t>(taps));
    const double fc = cutoff / rate;
    const int mid = taps / 2;
    double sum = 0.0;
    for (int n = 0; n < taps; ++n) {
        const int k = n - mid;
        const double sinc = k == 0 ? 2.0 * fc
            : std::sin(2.0 * std::numbers::pi * fc * k) / (std::numbers::pi * k);
        const double w = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * n / (taps - 1))
            + 0.08 * std::cos(4.0 * std::numbers::pi * n / (taps - 1));   // Blackman
        h[static_cast<std::size_t>(n)] = static_cast<float>(sinc * w);
        sum += sinc * w;
    }
    for (float& v : h)
        v = static_cast<float>(v / sum);
    return h;
}

} // namespace

struct IqReceiver::Air {
    IqReceiver* owner{nullptr};
    bool inverted{false};
    crdv_air_receiver rx{};
    std::uint32_t session{0};
    std::uint8_t pair[6]{};
    int pairFill{0};
    crdv_message_assembler message{};

    static void headerCb(void* ctx, const crdv_header_fields* f)
    {
        auto* air = static_cast<Air*>(ctx);
        RxHeader h;
        h.myCall = fieldText(f->mycall, sizeof(f->mycall));
        h.suffix = fieldText(f->suffix, sizeof(f->suffix));
        h.urCall = fieldText(f->urcall, sizeof(f->urcall));
        h.rpt1 = fieldText(f->rpt1, sizeof(f->rpt1));
        h.rpt2 = fieldText(f->rpt2, sizeof(f->rpt2));
        std::copy(std::begin(f->flags), std::end(f->flags), h.flags.begin());
        air->owner->onHeader(*air, h);
    }
    static void voiceCb(void* ctx, const std::uint8_t ambe[CRDV_AMBE_BYTES],
                        const std::uint8_t slow[CRDV_SLOW_FRAGMENT_BYTES], bool dataSync)
    {
        auto* air = static_cast<Air*>(ctx);
        air->owner->onVoice(*air, ambe, slow, dataSync);
    }
    static void endCb(void* ctx)
    {
        auto* air = static_cast<Air*>(ctx);
        air->owner->onEnd(*air);
    }

    void init(IqReceiver* o, bool inv)
    {
        owner = o;
        inverted = inv;
        crdv_air_callbacks cb{};
        cb.header = &Air::headerCb;
        cb.voice = &Air::voiceCb;
        cb.end = &Air::endCb;
        cb.context = this;
        crdv_air_receiver_init(&rx, &cb);
        // Tolerate a few bit errors in the data sync and let a clock slip of
        // a bit or two re-align instead of dropping the transmission.
        crdv_receive_sync_policy policy{};
        policy.max_hamming_distance = 3;
        policy.consecutive_miss_limit = 4;
        policy.sliding_reacquisition = true;
        policy.max_realign_bits = 2;
        crdv_air_receiver_set_sync_policy(&rx, &policy);
        resetSlow();
    }
    void resetSlow()
    {
        ++session;
        pairFill = 0;
        crdv_message_assembler_reset(&message, session);
    }
};

IqReceiver::IqReceiver(double inputRateHz, Callbacks callbacks)
    : m_inputRate(inputRateHz)
    , m_decimation(std::max(1, static_cast<int>(std::lround(inputRateHz / kTargetDemodRate))))
    , m_demodRate(inputRateHz / m_decimation)
    , m_samplesPerBit(m_demodRate / kBitRate)
    , m_callbacks(std::move(callbacks))
{
    const int taps = 32 * m_decimation + 1;
    m_taps = designLowpass(m_inputRate, kChannelCutoffHz, taps);
    m_history.assign(m_taps.size() * 2, {0.0f, 0.0f});
    m_window.assign(static_cast<std::size_t>(std::max(2L, std::lround(m_samplesPerBit))), 0.0f);
    m_normal = std::make_unique<Air>();
    m_inverted = std::make_unique<Air>();
    reset();
}

IqReceiver::~IqReceiver() = default;

void IqReceiver::reset()
{
    m_normal->init(this, false);
    m_inverted->init(this, true);
    m_active = nullptr;
    m_samplesSinceVoice = 0;
    m_lastMessage.clear();
    m_dc = 0.0f;
    m_bitPhase = 0.0;
    std::fill(m_window.begin(), m_window.end(), 0.0f);
}

void IqReceiver::process(const std::complex<float>* iq, std::size_t count, double offsetHz)
{
    const double step = -2.0 * std::numbers::pi * offsetHz / m_inputRate;
    const std::size_t n = m_taps.size();
    for (std::size_t i = 0; i < count; ++i) {
        const std::complex<float> lo(static_cast<float>(std::cos(m_ncoPhase)),
                                     static_cast<float>(std::sin(m_ncoPhase)));
        m_ncoPhase += step;
        if (m_ncoPhase > std::numbers::pi) m_ncoPhase -= 2.0 * std::numbers::pi;
        else if (m_ncoPhase < -std::numbers::pi) m_ncoPhase += 2.0 * std::numbers::pi;
        const std::complex<float> mixed = iq[i] * lo;

        // Doubled history: the newest n samples are always contiguous.
        m_history[m_historyPos] = mixed;
        m_history[m_historyPos + n] = mixed;
        m_historyPos = (m_historyPos + 1) % n;
        if (++m_decimPhase < m_decimation)
            continue;
        m_decimPhase = 0;
        const std::complex<float>* newest = &m_history[m_historyPos];   // oldest..newest
        std::complex<float> acc{0.0f, 0.0f};
        for (std::size_t k = 0; k < n; ++k)
            acc += newest[k] * m_taps[k];
        demodSample(acc);
    }
}

void IqReceiver::demodSample(std::complex<float> baseband)
{
    // FM discriminator, normalised so +/-1 is the nominal +/-1.2 kHz deviation.
    const std::complex<float> d = baseband * std::conj(m_prev);
    m_prev = baseband;
    float v = static_cast<float>(std::atan2(d.imag(), d.real()) * m_demodRate
                                 / (2.0 * std::numbers::pi * kDeviationHz));
    if (!std::isfinite(v)) v = 0.0f;

    // Transmitter frequency error shows up as DC. Track it quickly while
    // searching (the bit-sync preamble is balanced), slowly once locked.
    const float alpha = static_cast<float>(1.0 / ((m_active ? 0.1 : 0.01) * m_demodRate));
    m_dc += alpha * (v - m_dc);
    v -= m_dc;

    // Zero-crossing clock recovery: GMSK crossings sit on bit boundaries.
    const double prevPhase = m_bitPhase;
    m_bitPhase += 1.0 / m_samplesPerBit;
    if ((v >= 0.0f) != (m_lastValue >= 0.0f) && m_lastValue != v) {
        const double t = m_lastValue / (m_lastValue - v);             // 0..1 between samples
        double crossing = prevPhase + t / m_samplesPerBit;
        crossing -= std::floor(crossing + 0.5);                      // error vs boundary, -0.5..0.5
        m_bitPhase -= (m_active ? kClockGainLocked : kClockGainSearch) * crossing;
    }
    m_lastValue = v;

    m_window[m_windowPos] = v;
    m_windowPos = (m_windowPos + 1) % m_window.size();

    if (m_bitPhase >= 1.0) {
        m_bitPhase -= 1.0;
        // Decide on the middle half of the bit (oldest..newest in the ring).
        const std::size_t w = m_window.size();
        float sum = 0.0f;
        for (std::size_t k = w / 4; k < w - w / 4; ++k)
            sum += m_window[(m_windowPos + k) % w];
        pushBit(sum > 0.0f ? 1u : 0u);
    }

    if (m_active) {
        if (++m_samplesSinceVoice > static_cast<std::uint64_t>(kVoiceTimeoutSeconds * m_demodRate)) {
            ++m_stats.timeouts;
            Air* was = m_active;
            onEnd(*was);
            crdv_air_receiver_cancel(&m_normal->rx);
            crdv_air_receiver_cancel(&m_inverted->rx);
        }
    }
}

void IqReceiver::pushBit(std::uint8_t bit)
{
    crdv_air_receiver_push(&m_normal->rx, &bit, 1);
    const std::uint8_t inverted = bit ^ 1u;
    crdv_air_receiver_push(&m_inverted->rx, &inverted, 1);
}

void IqReceiver::onHeader(Air& air, const RxHeader& header)
{
    if (m_active && m_active != &air)
        return;
    if (m_active == &air)
        onEnd(air);   // a new header without an end frame: close the old one
    m_active = &air;
    m_samplesSinceVoice = 0;
    m_lastMessage.clear();
    air.resetSlow();
    ++m_stats.headers;
    if (m_callbacks.header)
        m_callbacks.header(header);
}

void IqReceiver::onVoice(Air& air, const std::uint8_t* ambe, const std::uint8_t* slow, bool dataSync)
{
    if (m_active != &air)
        return;
    m_samplesSinceVoice = 0;
    ++m_stats.voiceFrames;
    if (m_callbacks.voice)
        m_callbacks.voice(ambe);

    if (dataSync) {
        air.resetSlow();
        return;
    }
    std::uint8_t fragment[CRDV_SLOW_FRAGMENT_BYTES];
    std::memcpy(fragment, slow, sizeof(fragment));
    crdv_slow_xor(fragment);
    std::memcpy(air.pair + air.pairFill, fragment, sizeof(fragment));
    air.pairFill += static_cast<int>(sizeof(fragment));
    if (air.pairFill < 6)
        return;
    air.pairFill = 0;
    std::uint8_t complete[CRDV_MESSAGE_BYTES];
    bool fresh = false;
    if (crdv_message_assembler_push(&air.message, air.session, air.pair, complete, &fresh) == CRDV_OK
        && fresh) {
        const std::string text = fieldText(reinterpret_cast<const char*>(complete), sizeof(complete));
        if (text != m_lastMessage) {
            m_lastMessage = text;
            ++m_stats.messages;
            if (m_callbacks.message)
                m_callbacks.message(text);
        }
    }
}

void IqReceiver::onEnd(Air& air)
{
    if (m_active != &air)
        return;
    m_active = nullptr;
    m_samplesSinceVoice = 0;
    ++m_stats.ends;
    if (m_callbacks.end)
        m_callbacks.end();
}

} // namespace AetherSDR::dstar
