#pragma once

#include <cmath>

namespace AetherSDR::HostSpectrumCalibration {

// Hl2Spectrum uses a symmetric Hann window and divides magnitude by sum(w)/2.
// Undo that factor of two, then divide POWER by the window's equivalent noise
// bandwidth Fs*sum(w*w)/sum(w)^2 = 1.5*Fs/(N-1). This is a two-sided complex-IQ
// density: no further factor of two. Integrating the linear density over Hz
// recovers signal power; a single tone's peak is not its integrated dBm value.
inline double hannNoiseBandwidthHz(double sampleRateHz, int fftSize) noexcept
{
    if (!std::isfinite(sampleRateHz) || sampleRateHz <= 0.0 || fftSize < 4) {
        return 1.0;
    }
    return 1.5 * sampleRateHz / (fftSize - 1);
}

inline double densityOffsetDb(double sampleRateHz, int fftSize,
                              double referenceDb, double frontEndCorrectionDb,
                              double trimDb) noexcept
{
    return -20.0 * std::log10(2.0) + referenceDb + frontEndCorrectionDb + trimDb
        - 10.0 * std::log10(hannNoiseBandwidthHz(sampleRateHz, fftSize));
}

// SunSDR2 DX's existing four-state front end, also documented by
// ArtemisSDR-Next SunSdrRxLevelCalibration.FrontEndCorrectionDb:
// attenuation is added back; preamplifier gain is subtracted.
inline double sunFrontEndCorrectionDb(int state) noexcept
{
    return state >= 0 && state <= 3 ? 20.0 - 10.0 * state : 0.0;
}
} // namespace AetherSDR::HostSpectrumCalibration
