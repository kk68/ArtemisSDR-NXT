#pragma once

#include "core/RadioSettingsScope.h"

#include <QMap>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <optional>

namespace AetherSDR {

struct TxPowerCalibrationPoint {
    int drivePercent{0};
    double measuredWatts{0.0};
    double measuredSwr{1.0};
    double radioMeterWatts{-1.0};
    double radioForwardAdc{-1.0};
    double radioReverseAdc{-1.0};
};

// A monotonic, piecewise-linear map between the radio's drive control and an
// external reference wattmeter. Curves deliberately stop at their measured
// endpoints: calibration must never extrapolate an untested high-power drive.
class TxPowerCalibrationCurve {
public:
    [[nodiscard]] bool setPoints(QVector<TxPowerCalibrationPoint> points,
                                 QString* error = nullptr);
    [[nodiscard]] const QVector<TxPowerCalibrationPoint>& points() const noexcept
    {
        return m_points;
    }
    [[nodiscard]] bool isUsable() const noexcept { return m_points.size() >= 2; }
    [[nodiscard]] std::optional<double> wattsForDrive(double drivePercent) const;
    [[nodiscard]] std::optional<double> driveForWatts(double watts) const;
    // Prefer raw ADC anchors when supplied; outside their range return no
    // correction instead of falling back to an older factory-watts scale.
    // Voltage detectors interpolate sqrt(watts) against ADC, then square;
    // the default retains linear watts for other detector types.
    [[nodiscard]] std::optional<double> correctedRadioMeterWatts(
        double radioMeterWatts, double forwardAdc = -1.0,
        bool voltageDetector = false) const;
    [[nodiscard]] std::optional<double> correctedForwardWattsForAdc(
        double adc, bool voltageDetector = false) const;
    [[nodiscard]] std::optional<double> correctedReflectedWattsForAdc(
        double adc, bool voltageDetector = false) const;

private:
    QVector<TxPowerCalibrationPoint> m_points;
};

// Holds a bounded measurement window. Callers can use a stability-checked
// median for averaged values or the maximum for settled LP-500 live peak.
class TxPowerSampleWindow {
public:
    void add(double watts);
    void clear();
    [[nodiscard]] int size() const noexcept { return m_samples.size(); }
    [[nodiscard]] std::optional<double> stableMedian(
        int minimumSamples = 8, double maximumRelativeSpread = 0.08) const;
    [[nodiscard]] std::optional<double> maximum(int minimumSamples = 8) const;
    [[nodiscard]] std::optional<double> settledPeak(int minimumSamples = 8) const;

private:
    QVector<double> m_samples;
};

// ── Drive prediction for a sweep and for an uncalibrated band ─────────────
// The drive control scales the DAC amplitude (pihpsdr radio.c calcLevel:
// target volts = sqrt(mW * 0.05), byte = volts * 255; Thetis is the same),
// so output power goes with the SQUARE of drive. A sweep that steps with a
// linear watts-per-drive guess lands at (target/known)^2 of what it meant
// to: that is how a 100 W request became 200+ W on 20 m on the ANAN-7000DLE
// (KK68, 2026-09-14). Stepping uses an exponent of at least 2, so a step
// up can only undershoot (the retry then bisects upward); a fitted exponent
// above 2 (a PA already compressing) makes the step smaller still.
inline constexpr double kDefaultDriveExponent = 2.0;
inline constexpr double kMinimumDriveExponent = 2.0;
inline constexpr double kMaximumDriveExponent = 3.0;
// A band without a curve borrows the nearest calibrated band's curve with the
// drive scaled down by this factor (-8 dB of power under the square law).
// The 7000DLE's PA gain differs per band by several dB (20 m measured about
// 4 dB hotter than 40 m), so the margin keeps an unmeasured band well under
// the request until it is calibrated.
inline constexpr double kUncalibratedBandDriveScale = 0.4;

[[nodiscard]] double predictDriveForWatts(double knownDrive, double knownWatts,
                                          double targetWatts,
                                          double exponent = kDefaultDriveExponent);
// Exponent from the two highest-drive points with distinct drive and power,
// clamped to [kMinimumDriveExponent, kMaximumDriveExponent]; the default when
// fewer than two such points exist.
[[nodiscard]] double fittedDriveExponent(const QVector<TxPowerCalibrationPoint>& points);
// Geometric centre of a calibration band ("40m" -> 7.15), 0 when unknown.
[[nodiscard]] double calibrationBandCentreMhz(const QString& band);
// The usable curve closest in log-frequency to `band`, excluding `band`.
[[nodiscard]] std::optional<QString> nearestCalibratedBand(
    const QMap<QString, TxPowerCalibrationCurve>& curves, const QString& band);

class TxPowerCalibrationStore {
public:
    static QMap<QString, TxPowerCalibrationCurve> load(const RadioSettingsScope& scope);
    static bool save(const RadioSettingsScope& scope,
                     const QMap<QString, TxPowerCalibrationCurve>& curves);
    [[nodiscard]] static QJsonObject exportDocument(
        const QMap<QString, TxPowerCalibrationCurve>& curves);
    [[nodiscard]] static std::optional<QMap<QString, TxPowerCalibrationCurve>>
        importDocument(const QJsonObject& document, QString* error = nullptr);
};

} // namespace AetherSDR
