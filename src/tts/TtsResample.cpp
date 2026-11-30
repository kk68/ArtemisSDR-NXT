#include "tts/TtsResample.h"

#include "core/Resampler.h"

#include <QByteArray>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR {

TtsStreamResampler::TtsStreamResampler() = default;
TtsStreamResampler::~TtsStreamResampler() = default;

void TtsStreamResampler::reset()
{
    m_resampler.reset();
    m_skip = 0;
}

std::vector<float> TtsStreamResampler::append(const std::vector<float>& input, int rate)
{
    if (rate == 48000) {
        return input;
    }
    if (!m_resampler) {
        m_resampler = std::make_unique<Resampler>(rate, 48000, 4096, 12.0);
        m_skip = static_cast<size_t>(std::llround(
            m_resampler->groupDelayInputFrames() * 48000.0 / rate));
    }
    std::vector<float> output;
    for (size_t pos = 0; pos < input.size(); pos += 4096) {
        const QByteArray block = m_resampler->process(input.data() + pos,
            static_cast<int>(std::min(size_t{4096}, input.size() - pos)));
        const size_t count = static_cast<size_t>(block.size()) / sizeof(float);
        const size_t skip = std::min(count, m_skip);
        m_skip -= skip;
        const size_t offset = output.size();
        output.resize(offset + count - skip);
        if (count > skip) {
            std::memcpy(output.data() + offset, block.constData() + skip * sizeof(float),
                        (count - skip) * sizeof(float));
        }
    }
    return output;
}

std::vector<float> TtsStreamResampler::finish()
{
    if (!m_resampler) {
        return {};
    }
    const std::vector<float> silence(static_cast<size_t>(m_resampler->groupDelayInputFrames()), 0.0f);
    std::vector<float> tail = append(silence, static_cast<int>(m_resampler->srcRate()));
    reset();
    return tail;
}

std::vector<float> ttsResampleMono(const std::vector<float>& in, int srcRate, int dstRate)
{
    if (in.empty() || srcRate <= 0 || dstRate <= 0) {
        return {};
    }
    if (srcRate == dstRate) {
        return in;
    }
    // Voice transition band per TxVoiceProcessor::kVoiceSrcTransitionBandPercent.
    Resampler rs(srcRate, dstRate, 8192, 12.0);
    const int tail = std::max(rs.groupDelayInputFrames(), 0);
    std::vector<float> padded = in;
    padded.insert(padded.end(), static_cast<size_t>(tail), 0.0f);

    std::vector<float> out;
    out.reserve(static_cast<size_t>(static_cast<double>(padded.size()) * dstRate / srcRate) + 64);
    constexpr size_t kBlock = 4096;
    for (size_t pos = 0; pos < padded.size(); pos += kBlock) {
        const int n = static_cast<int>(std::min(kBlock, padded.size() - pos));
        const QByteArray chunk = rs.process(padded.data() + pos, n);
        const size_t count = static_cast<size_t>(chunk.size()) / sizeof(float);
        const size_t old = out.size();
        out.resize(old + count);
        std::memcpy(out.data() + old, chunk.constData(), count * sizeof(float));
    }
    const size_t lead = static_cast<size_t>(std::llround(
        static_cast<double>(tail) * dstRate / srcRate));
    if (out.size() > lead) {
        out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(lead));
    }
    return out;
}

} // namespace AetherSDR
