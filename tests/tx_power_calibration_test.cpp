#include "core/AnanPaGainModel.h"
#include "core/TxPowerCalibration.h"

#include <QCoreApplication>

#include <cmath>
#include <iostream>

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) {
        ++failures;
    }
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    using namespace AetherSDR;

    TxPowerCalibrationCurve curve;
    check(curve.setPoints({{10, 8.0, 1.12}, {5, 3.4, 1.08}, {50, 52.0, 1.20}}),
          "accepts and sorts a monotonic measured curve");
    check(curve.isUsable(), "two or more points make a curve usable");
    check(std::abs(curve.wattsForDrive(7.5).value_or(-1.0) - 5.7) < 0.001,
          "interpolates displayed power from drive");
    check(std::abs(curve.driveForWatts(5.7).value_or(-1.0) - 7.5) < 0.001,
          "inverts measured power to drive");
    check(!curve.wattsForDrive(4.0), "does not extrapolate below measured range");
    check(!curve.driveForWatts(60.0), "does not extrapolate above measured range");

    TxPowerCalibrationCurve meterCurve;
    check(meterCurve.setPoints({{10, 10.0, 1.5, 8.0, 100.0, 20.0},
                                {50, 50.0, 2.0, 60.0, 500.0, 100.0}}),
          "accepts simultaneous radio-meter anchors");
    check(std::abs(meterCurve.correctedRadioMeterWatts(34.0).value_or(-1.0)
                   - 30.0) < 0.001,
          "corrects internal radio power through LP-500 anchors");
    TxPowerCalibrationCurve oldScale;
    check(oldScale.setPoints({{8, 9.2, 1.29, 13.0710957405, 855.5, -1},
                             {19, 73.2, 1.18, 110.539754473, 2453.5, 98},
                             {23, 101.2, 1.20, 152.005259698, 2874, 136}}),
          "accepts pre-7000DLE-scaling calibration evidence");
    check(std::abs(oldScale.correctedRadioMeterWatts(5.0, 855.5)
                       .value_or(-1.0) - 9.2) < 0.001,
          "raw ADC anchors take precedence over obsolete watts at low power");
    check(std::abs(oldScale.correctedRadioMeterWatts(100.0, 2874)
                       .value_or(-1.0) - 101.2) < 0.001,
          "raw ADC anchors take precedence at high power");
    check(!oldScale.correctedRadioMeterWatts(109.0, 2994),
          "above ADC range does not fall back to an obsolete watts correction");
    check(!oldScale.correctedRadioMeterWatts(1.0, 200),
          "below ADC range does not fall back to an obsolete watts correction");
    // ANAN bridge counts measure voltage, while watts are voltage squared.
    // A synthetic detector with offset 20 makes the midpoint unambiguous:
    // ADC 120 = 1 W, ADC 320 = 9 W, ADC 220 = 4 W (not 5 W).
    TxPowerCalibrationCurve voltageCurve;
    check(voltageCurve.setPoints({{10, 1.0, 3.0, 1.0, 120.0, 70.0},
                                  {30, 9.0, 3.0, 9.0, 320.0, 170.0}}),
          "accepts voltage-detector anchors");
    check(std::abs(voltageCurve.correctedForwardWattsForAdc(220, true)
                       .value_or(-1) - 4.0) < 1e-9,
          "voltage detector interpolates amplitude before squaring to watts");
    check(std::abs(voltageCurve.correctedReflectedWattsForAdc(120, true)
                       .value_or(-1) - 1.0) < 1e-9,
          "reflected detector uses the same voltage-domain interpolation");
    check(std::abs(voltageCurve.correctedForwardWattsForAdc(220)
                       .value_or(-1) - 5.0) < 1e-9,
          "other detector families retain their existing interpolation");
    check(std::abs(voltageCurve.correctedForwardWattsForAdc(120, true)
                       .value_or(-1) - 1.0) < 1e-9
              && std::abs(voltageCurve.correctedForwardWattsForAdc(320, true)
                              .value_or(-1) - 9.0) < 1e-9,
          "voltage interpolation preserves both measured endpoints");
    check(!voltageCurve.correctedForwardWattsForAdc(321, true)
              && !voltageCurve.correctedForwardWattsForAdc(119, true),
          "voltage interpolation does not extrapolate beyond calibration");
    check(std::abs(oldScale.correctedRadioMeterWatts(48.6, 2010, true)
                       .value_or(-1) - 49.322561) < 0.001,
          "40m voltage interpolation matches the operator's LP-500 49 W check");
    check(std::abs(meterCurve.correctedForwardWattsForAdc(300.0)
                       .value_or(-1.0) - 30.0) < 0.001,
          "maps raw forward ADC through LP-500 watts anchors");
    check(meterCurve.correctedReflectedWattsForAdc(60.0).has_value(),
          "maps raw reverse ADC through LP-500 reflected-power anchors");

    TxPowerCalibrationCurve unsafe;
    check(!unsafe.setPoints({{5, 3.4}, {10, 3.2}}),
          "rejects a decreasing power curve");
    check(!unsafe.setPoints({{5, 3.4}, {5, 4.0}}),
          "rejects duplicate drive points");

    TxPowerSampleWindow stable;
    for (double sample : {3.4, 3.4, 3.2, 3.4, 3.4, 3.4, 3.4, 9.0, 3.4, 3.4}) {
        stable.add(sample);
    }
    check(std::abs(stable.stableMedian().value_or(-1.0) - 3.4) < 0.001,
          "stable live-peak median rejects one meter spike");
    check(std::abs(stable.maximum().value_or(-1.0) - 9.0) < 0.001,
          "settled live-peak window captures its maximum");
    check(std::abs(stable.settledPeak().value_or(-1.0) - 3.4) < 0.001,
          "settled live peak rejects one isolated maximum");

    TxPowerSampleWindow moving;
    for (double sample : {2.0, 2.5, 3.0, 3.5, 4.0, 4.5, 5.0, 5.5}) {
        moving.add(sample);
    }
    check(!moving.stableMedian(), "rejects an unsettled carrier");

    // Square-law stepping (pihpsdr calcLevel: drive byte is proportional to
    // sqrt(watts)); a linear guess would have asked for 4x the power.
    check(std::abs(predictDriveForWatts(20.0, 25.0, 100.0) - 40.0) < 1e-9,
          "square law: four times the watts needs twice the drive");
    check(std::abs(predictDriveForWatts(40.0, 100.0, 25.0) - 20.0) < 1e-9,
          "square law: stepping down");
    check(predictDriveForWatts(20.0, 0.0, 100.0) == 20.0,
          "no measured power: the known drive comes back unchanged");
    check(fittedDriveExponent({}) == kDefaultDriveExponent, "no points: default exponent 2");
    check(std::abs(fittedDriveExponent({{10, 4.0}, {20, 16.0}}) - 2.0) < 1e-9,
          "fitted exponent from two points");
    check(std::abs(fittedDriveExponent({{10, 4.0}, {20, 8.0}}) - kMinimumDriveExponent) < 1e-9,
          "a linear-looking PA still steps as square law (conservative)");
    check(std::abs(fittedDriveExponent({{10, 1.0}, {20, 32.0}}) - kMaximumDriveExponent) < 1e-9,
          "exponent clamps at 3");
    check(std::abs(fittedDriveExponent({{10, 4.0}, {20, 16.0}, {30, 16.0}}) - 2.0) < 1e-9,
          "a saturated top pair is skipped for the pair below it");

    // Borrowing: an unmeasured band takes the nearest calibrated band.
    QMap<QString, TxPowerCalibrationCurve> bands;
    TxPowerCalibrationCurve forty;
    check(forty.setPoints({{10, 8.0}, {30, 60.0}}), "40 m donor curve");
    bands.insert(QStringLiteral("40m"), forty);
    TxPowerCalibrationCurve ten;
    check(ten.setPoints({{10, 5.0}, {30, 50.0}}), "10 m donor curve");
    bands.insert(QStringLiteral("10m"), ten);
    check(nearestCalibratedBand(bands, QStringLiteral("20m")) == QStringLiteral("40m"),
          "20 m borrows 40 m, the nearest calibrated band in log-frequency");
    check(nearestCalibratedBand(bands, QStringLiteral("12m")) == QStringLiteral("10m"),
          "12 m borrows 10 m");
    check(nearestCalibratedBand(bands, QStringLiteral("40m")) == QStringLiteral("10m"),
          "a band never borrows itself");
    check(!nearestCalibratedBand({}, QStringLiteral("20m")), "nothing calibrated: nothing to borrow");
    check(!nearestCalibratedBand(bands, QStringLiteral("GEN")), "unknown band: nothing to borrow");
    check(std::abs(calibrationBandCentreMhz(QStringLiteral("40m")) - std::sqrt(7.0 * 7.3)) < 1e-9,
          "band centre is geometric");
    check(std::abs(kUncalibratedBandDriveScale - 0.4) < 1e-9,
          "borrowed drive is derated to 40 % (about -8 dB of power)");
    // ---- Thetis' PA gain model for the ANAN (AnanPaGainModel) ----
    // Reference points: Thetis' 7000DLE table, and KK68's LP-500 runs
    // (2026-09-15): 40 m 101.2 W at 23 % (byte 59), 20 m 242 W predicted
    // and "200+ W" seen at 40 % drive.
    check(std::abs(ananDefaultPaGainDb(QStringLiteral("40m")).value_or(0.0) - 50.8) < 1e-9
              && std::abs(ananDefaultPaGainDb(QStringLiteral("6m")).value_or(0.0) - 44.6) < 1e-9
              && !ananDefaultPaGainDb(QStringLiteral("GEN")),
          "pa model: Thetis' 7000DLE gain table by band, nothing for GEN");
    check(std::abs(ananDrivePercentForWatts(100.0, 50.8) - 26.0) < 0.3,
          "pa model: 100 W on 40 m at the default gain is 26 % drive (byte 66)");
    check(std::abs(ananPaGainDbForMeasurement(23.0, 101.2) - 51.9) < 0.1,
          "pa model: 101.2 W at 23 % implies a 51.9 dB PA gain");
    check(std::abs(ananWattsForDrivePercent(40.0, 50.9) - 242.0) < 3.0,
          "pa model: 40 % drive on 20 m at the default gain is about 242 W");
    {
        const double gain = 51.9;
        const double drive = ananDrivePercentForWatts(37.0, gain);
        check(std::abs(ananWattsForDrivePercent(drive, gain) - 37.0) < 0.05
                  && std::abs(ananPaGainDbForMeasurement(drive, 37.0) - gain) < 0.01,
              "pa model: watts -> drive -> watts and the implied gain round-trip");
    }
    check(ananDrivePercentForWatts(5000.0, 50.8) == 100.0 && ananDrivePercentForWatts(0.0, 50.8) == 0.0,
          "pa model: drive saturates at 100 % and is 0 for 0 W");
    check(ananBandMaxCalibrationWatts(QStringLiteral("12m")) == 75.0
              && ananBandMaxCalibrationWatts(QStringLiteral("20m")) == 100.0,
          "pa model: Thetis calibrates 12/10/6 m to 75 W, the rest to 100 W");
    return failures == 0 ? 0 : 1;
}
