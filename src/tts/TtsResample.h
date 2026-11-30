#pragma once

#include <vector>
#include <memory>

namespace AetherSDR {

class Resampler;

// Maintains filter history across transport chunks, trimming delay only once.
class TtsStreamResampler {
public:
    TtsStreamResampler();
    ~TtsStreamResampler();
    void reset();
    std::vector<float> append(const std::vector<float>& input, int rate);
    std::vector<float> finish();
private:
    std::unique_ptr<Resampler> m_resampler;
    size_t m_skip = 0;
};

// Resample a mono clip between two fixed rates with the r8brain wrapper the
// TX voice processor uses, compensating the filter's group delay so the clip
// starts at its first sample and keeps its tail. Same rate in and out returns
// a copy. Lives in the tts library so GUI code never includes the vendor
// resampler header itself.
std::vector<float> ttsResampleMono(const std::vector<float>& in, int srcRate, int dstRate);

} // namespace AetherSDR
