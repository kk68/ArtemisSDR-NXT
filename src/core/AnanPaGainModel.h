// =================================================================
// src/core/AnanPaGainModel.h  (AetherSunSDR)
// =================================================================
// Thetis' power model for the ANAN family, as the base every band starts
// from before (and beyond) its own LP-500 curve.
//
// Thetis (console.cs, the PWR slider handler; NetworkIO.SetOutputPower)
// never calibrates a curve. The Drive slider is watts; the drive byte is:
//
//   target_dBm = 10 log10(W * 1000) - PAgain(band)          // dB, per model
//   volts      = sqrt(10^(target_dBm / 10) * 0.05)          // into 50 ohm
//   fraction   = min(volts / 0.8, 1.0) * 1.02, clamped to 1
//   byte       = 255 * fraction
//
// A pure square law with one gain figure per band. Its ANAN-7000DLE table
// (clsHardwareSpecific.cs DefaultPAGainsForBands) reproduced KK68's
// 7000DLE MkII within 1..2 dB on every band measured with an LP-500
// (2026-09-15): 40 m 51.9 dB vs 50.8, 20 m 52.8 vs 50.9, 17 m 51.5 vs
// 50.5, 12 m 49.5 vs 47.9. So the table's shape holds and a radio differs
// by a near-constant offset, which is what the measured bands supply.
//
// Our drive percent is 100 * fraction (AnanBackend::driveByteForPercent is
// percent * 2.55), so 100 W on 40 m at the default gain is 26 % = byte 66.
// =================================================================
#pragma once

#include <QString>

#include <optional>

namespace AetherSDR {

// Thetis' default PA gain (dB) for the ANAN-7000DLE / G2 family, by the
// band keys TxPowerCalibration uses ("160m".."6m"). Nothing for "GEN" or
// unknown keys.
[[nodiscard]] std::optional<double> ananDefaultPaGainDb(const QString& band);

// Drive percent (0..100, fractional) that asks the PA for `watts` at
// `gainDb`. Never above 100: the byte saturates, as in Thetis.
[[nodiscard]] double ananDrivePercentForWatts(double watts, double gainDb);

// The inverse for the estimate readouts: watts the model expects from a
// drive percent at `gainDb`.
[[nodiscard]] double ananWattsForDrivePercent(double drivePercent, double gainDb);

// The gain a measurement implies: `watts` came out of `drivePercent`.
// Feeding a band's top LP-500 point here turns a curve into one number the
// model can extrapolate from, and the mean over calibrated bands is the
// radio's offset from the default table.
[[nodiscard]] double ananPaGainDbForMeasurement(double drivePercent, double watts);

// Thetis CalibratePAGain caps 12 m, 10 m and 6 m at 75 W on this family and
// everything else at 100 W: the top target an LP-500 sweep should ask for.
[[nodiscard]] double ananBandMaxCalibrationWatts(const QString& band);

} // namespace AetherSDR
