// =================================================================
// src/core/AnanPaGainModel.cpp  (AetherSunSDR)
// =================================================================
// See AnanPaGainModel.h. Constants are Thetis' (console.cs power handler,
// NetworkIO.SetOutputPower, clsHardwareSpecific.cs DefaultPAGainsForBands,
// console.cs CalibratePAGain max_pwr), v2.10.3.x.
// =================================================================

#include "core/AnanPaGainModel.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
constexpr double kLoadOhms = 50.0;
constexpr double kVoltsFullScale = 0.8;     // Thetis: RadioVolume = volts / 0.8
constexpr double kOutputPowerTrim = 1.02;   // Audio.RadioVolume setter: value * 1.02

struct BandGain { const char* name; double gainDb; double maxCalWatts; };
// ANAN-7000DLE / G2 / G2E / Velina Pro 3 / Red Pitaya row of the table.
constexpr BandGain kAnan7000[] = {
    {"160m", 47.9, 100.0}, {"80m", 50.5, 100.0}, {"60m", 50.8, 100.0},
    {"40m", 50.8, 100.0},  {"30m", 50.9, 100.0}, {"20m", 50.9, 100.0},
    {"17m", 50.5, 100.0},  {"15m", 47.0, 100.0}, {"12m", 47.9, 75.0},
    {"10m", 46.5, 75.0},   {"6m", 44.6, 75.0},
};

const BandGain* find(const QString& band)
{
    for (const BandGain& b : kAnan7000) {
        if (band == QLatin1String(b.name)) return &b;
    }
    return nullptr;
}
} // namespace

std::optional<double> ananDefaultPaGainDb(const QString& band)
{
    const BandGain* b = find(band);
    if (!b) return std::nullopt;
    return b->gainDb;
}

double ananDrivePercentForWatts(double watts, double gainDb)
{
    if (!(watts > 0.0) || !std::isfinite(gainDb)) return 0.0;
    const double targetDbm = 10.0 * std::log10(watts * 1000.0) - gainDb;
    const double milliwatts = std::pow(10.0, targetDbm / 10.0);
    const double volts = std::sqrt(milliwatts * kLoadOhms / 1000.0);
    const double fraction = std::min(1.0, std::min(volts / kVoltsFullScale, 1.0) * kOutputPowerTrim);
    return fraction * 100.0;
}

double ananWattsForDrivePercent(double drivePercent, double gainDb)
{
    const double fraction = std::clamp(drivePercent, 0.0, 100.0) / 100.0;
    if (!(fraction > 0.0) || !std::isfinite(gainDb)) return 0.0;
    const double volts = fraction / kOutputPowerTrim * kVoltsFullScale;
    const double milliwatts = volts * volts / kLoadOhms * 1000.0;
    const double dbm = 10.0 * std::log10(milliwatts) + gainDb;
    return std::pow(10.0, dbm / 10.0) / 1000.0;
}

double ananPaGainDbForMeasurement(double drivePercent, double watts)
{
    const double fraction = std::clamp(drivePercent, 0.0, 100.0) / 100.0;
    if (!(fraction > 0.0) || !(watts > 0.0)) return 0.0;
    const double volts = fraction / kOutputPowerTrim * kVoltsFullScale;
    const double driveDbm = 10.0 * std::log10(volts * volts / kLoadOhms * 1000.0);
    return 10.0 * std::log10(watts * 1000.0) - driveDbm;
}

double ananBandMaxCalibrationWatts(const QString& band)
{
    const BandGain* b = find(band);
    return b ? b->maxCalWatts : 100.0;
}

} // namespace AetherSDR
