#pragma once

#include <algorithm>
#include <cmath>

namespace AetherSDR {

// Convert the operator's 1-100 sensitivity control to a linear RMS threshold.
// Audio levels are logarithmic: interpolating the amplitude linearly made the
// default 80% setting require 0.0109 RMS, while real post-DSP SunSDR speech is
// commonly around 0.004 RMS. A logarithmic curve preserves useful adjustment
// across the range and puts 80% near 0.0013 RMS, above the measured noise floor
// but below normal speech.
inline float asrSensitivityToRms(int percent)
{
    percent = std::clamp(percent, 1, 100);
    constexpr float leastSensitive = 0.050f;
    constexpr float mostSensitive = 0.0005f;
    const float position = static_cast<float>(percent - 1) / 99.0f;
    return leastSensitive * std::pow(mostSensitive / leastSensitive, position);
}

} // namespace AetherSDR
