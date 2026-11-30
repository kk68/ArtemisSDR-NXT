#include "core/TxPowerCalibration.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {
namespace {

double interpolate(double x, double x0, double y0, double x1, double y1)
{
    if (x1 == x0) {
        return y0;
    }
    return y0 + ((x - x0) / (x1 - x0)) * (y1 - y0);
}

} // namespace

double predictDriveForWatts(double knownDrive, double knownWatts,
                            double targetWatts, double exponent)
{
    if (!std::isfinite(knownDrive) || !std::isfinite(knownWatts)
        || !std::isfinite(targetWatts) || knownDrive <= 0.0 || knownWatts <= 0.0
        || targetWatts <= 0.0 || !std::isfinite(exponent) || exponent <= 0.0) {
        return knownDrive;
    }
    return knownDrive * std::pow(targetWatts / knownWatts, 1.0 / exponent);
}

double fittedDriveExponent(const QVector<TxPowerCalibrationPoint>& points)
{
    QVector<TxPowerCalibrationPoint> sorted = points;
    std::sort(sorted.begin(), sorted.end(),
              [](const TxPowerCalibrationPoint& a, const TxPowerCalibrationPoint& b) {
        return a.drivePercent < b.drivePercent;
    });
    for (int i = sorted.size() - 1; i >= 1; --i) {
        const TxPowerCalibrationPoint& hi = sorted[i];
        const TxPowerCalibrationPoint& lo = sorted[i - 1];
        if (hi.drivePercent <= lo.drivePercent || hi.drivePercent <= 0
            || lo.drivePercent <= 0 || hi.measuredWatts <= 0.0 || lo.measuredWatts <= 0.0
            || hi.measuredWatts <= lo.measuredWatts) {
            continue;
        }
        const double exponent = std::log(hi.measuredWatts / lo.measuredWatts)
            / std::log(static_cast<double>(hi.drivePercent) / lo.drivePercent);
        if (std::isfinite(exponent)) {
            return std::clamp(exponent, kMinimumDriveExponent, kMaximumDriveExponent);
        }
    }
    return kDefaultDriveExponent;
}

double calibrationBandCentreMhz(const QString& band)
{
    // The same identities RadioModel::calibrationBandForMhz produces
    // (BandDefs.h edges); geometric centres.
    struct Centre { const char* name; double lowMhz; double highMhz; };
    static constexpr Centre kCentres[] = {
        {"160m", 1.8, 2.0},      {"80m", 3.5, 4.0},     {"60m", 5.3305, 5.4064},
        {"40m", 7.0, 7.3},       {"30m", 10.1, 10.15},  {"20m", 14.0, 14.35},
        {"17m", 18.068, 18.168}, {"15m", 21.0, 21.45},  {"12m", 24.89, 24.99},
        {"10m", 28.0, 29.7},     {"6m", 50.0, 54.0},
    };
    for (const Centre& c : kCentres) {
        if (band == QLatin1String(c.name)) {
            return std::sqrt(c.lowMhz * c.highMhz);
        }
    }
    return 0.0;
}

std::optional<QString> nearestCalibratedBand(
    const QMap<QString, TxPowerCalibrationCurve>& curves, const QString& band)
{
    const double centre = calibrationBandCentreMhz(band);
    if (centre <= 0.0) {
        return std::nullopt;
    }
    std::optional<QString> best;
    double bestDistance = 0.0;
    for (auto it = curves.cbegin(); it != curves.cend(); ++it) {
        if (it.key() == band || !it.value().isUsable()) {
            continue;
        }
        const double other = calibrationBandCentreMhz(it.key());
        if (other <= 0.0) {
            continue;
        }
        const double distance = std::abs(std::log(other / centre));
        if (!best || distance < bestDistance) {
            best = it.key();
            bestDistance = distance;
        }
    }
    return best;
}

bool TxPowerCalibrationCurve::setPoints(QVector<TxPowerCalibrationPoint> points,
                                        QString* error)
{
    std::sort(points.begin(), points.end(),
              [](const TxPowerCalibrationPoint& a, const TxPowerCalibrationPoint& b) {
        return a.drivePercent < b.drivePercent;
    });
    int previousDrive = -1;
    double previousWatts = -1.0;
    for (const TxPowerCalibrationPoint& point : points) {
        if (point.drivePercent < 0 || point.drivePercent > 100
            || !std::isfinite(point.measuredWatts) || point.measuredWatts < 0.0
            || !std::isfinite(point.measuredSwr) || point.measuredSwr < 1.0) {
            if (error) {
                *error = QStringLiteral("Calibration points must use drive 0–100, finite non-negative power, and SWR of at least 1.0");
            }
            return false;
        }
        if (point.drivePercent <= previousDrive || point.measuredWatts <= previousWatts) {
            if (error) {
                *error = QStringLiteral("Calibration power must increase at every distinct drive point");
            }
            return false;
        }
        previousDrive = point.drivePercent;
        previousWatts = point.measuredWatts;
    }
    m_points = std::move(points);
    return true;
}

std::optional<double> TxPowerCalibrationCurve::wattsForDrive(double drivePercent) const
{
    if (!isUsable() || !std::isfinite(drivePercent)
        || drivePercent < m_points.front().drivePercent
        || drivePercent > m_points.back().drivePercent) {
        return std::nullopt;
    }
    for (int i = 1; i < m_points.size(); ++i) {
        const TxPowerCalibrationPoint& upper = m_points.at(i);
        if (drivePercent <= upper.drivePercent) {
            const TxPowerCalibrationPoint& lower = m_points.at(i - 1);
            return interpolate(drivePercent, lower.drivePercent, lower.measuredWatts,
                               upper.drivePercent, upper.measuredWatts);
        }
    }
    return m_points.back().measuredWatts;
}

std::optional<double> TxPowerCalibrationCurve::driveForWatts(double watts) const
{
    if (!isUsable() || !std::isfinite(watts)
        || watts < m_points.front().measuredWatts
        || watts > m_points.back().measuredWatts) {
        return std::nullopt;
    }
    for (int i = 1; i < m_points.size(); ++i) {
        const TxPowerCalibrationPoint& upper = m_points.at(i);
        if (watts <= upper.measuredWatts) {
            const TxPowerCalibrationPoint& lower = m_points.at(i - 1);
            return interpolate(watts, lower.measuredWatts, lower.drivePercent,
                               upper.measuredWatts, upper.drivePercent);
        }
    }
    return static_cast<double>(m_points.back().drivePercent);
}

std::optional<double> TxPowerCalibrationCurve::correctedRadioMeterWatts(
    double radioMeterWatts, double forwardAdc, bool voltageDetector) const
{
    // ADC anchors survive changes to a backend's factory watts conversion.
    // Once available, never switch to a potentially older watts scale at
    // their endpoints. Outside the measured range the caller uses native watts.
    if (std::isfinite(forwardAdc) && forwardAdc >= 0.0) {
        double firstAdc = -1.0;
        for (const TxPowerCalibrationPoint& point : m_points) {
            if (!std::isfinite(point.radioForwardAdc) || point.radioForwardAdc < 0.0) {
                continue;
            }
            if (firstAdc >= 0.0 && point.radioForwardAdc != firstAdc) {
                return correctedForwardWattsForAdc(forwardAdc, voltageDetector);
            }
            firstAdc = point.radioForwardAdc;
        }
    }
    if (!std::isfinite(radioMeterWatts)) {
        return std::nullopt;
    }
    QVector<TxPowerCalibrationPoint> anchors;
    for (const TxPowerCalibrationPoint& point : m_points) {
        if (std::isfinite(point.radioMeterWatts) && point.radioMeterWatts >= 0.0) {
            anchors.push_back(point);
        }
    }
    std::sort(anchors.begin(), anchors.end(),
              [](const TxPowerCalibrationPoint& a,
                 const TxPowerCalibrationPoint& b) {
        return a.radioMeterWatts < b.radioMeterWatts;
    });
    if (anchors.size() < 2 || radioMeterWatts < anchors.front().radioMeterWatts
        || radioMeterWatts > anchors.back().radioMeterWatts) {
        return std::nullopt;
    }
    for (int i = 1; i < anchors.size(); ++i) {
        const TxPowerCalibrationPoint& upper = anchors.at(i);
        const TxPowerCalibrationPoint& lower = anchors.at(i - 1);
        if (upper.radioMeterWatts <= lower.radioMeterWatts) {
            continue;
        }
        if (radioMeterWatts <= upper.radioMeterWatts) {
            return interpolate(radioMeterWatts,
                               lower.radioMeterWatts, lower.measuredWatts,
                               upper.radioMeterWatts, upper.measuredWatts);
        }
    }
    return std::nullopt;
}

namespace {
std::optional<double> interpolateAdcAnchors(
    const QVector<TxPowerCalibrationPoint>& points, double adc, bool forward,
    bool voltageDetector)
{
    if (!std::isfinite(adc)) {
        return std::nullopt;
    }
    QVector<std::pair<double, double>> anchors;
    for (const TxPowerCalibrationPoint& point : points) {
        const double count = forward ? point.radioForwardAdc : point.radioReverseAdc;
        const double watts = forward
            ? point.measuredWatts
            : point.measuredWatts
                * std::pow((point.measuredSwr - 1.0)
                               / (point.measuredSwr + 1.0), 2.0);
        if (std::isfinite(count) && count >= 0.0 && std::isfinite(watts)) {
            anchors.push_back({count, watts});
        }
    }
    std::sort(anchors.begin(), anchors.end());
    anchors.erase(std::unique(anchors.begin(), anchors.end(),
                              [](const auto& a, const auto& b) {
        return a.first == b.first;
    }), anchors.end());
    if (anchors.size() < 2 || adc < anchors.front().first
        || adc > anchors.back().first) {
        return std::nullopt;
    }
    for (qsizetype i = 1; i < anchors.size(); ++i) {
        if (adc <= anchors[i].first) {
            // A voltage detector is affine in sqrt(watts), not watts. Join
            // the measured amplitudes, then square once to recover power.
            const double lower = voltageDetector ? std::sqrt(anchors[i - 1].second)
                                                 : anchors[i - 1].second;
            const double upper = voltageDetector ? std::sqrt(anchors[i].second)
                                                 : anchors[i].second;
            const double value = interpolate(adc, anchors[i - 1].first, lower,
                                              anchors[i].first, upper);
            return voltageDetector ? value * value : value;
        }
    }
    return std::nullopt;
}
} // namespace

std::optional<double> TxPowerCalibrationCurve::correctedForwardWattsForAdc(
    double adc, bool voltageDetector) const
{
    return interpolateAdcAnchors(m_points, adc, true, voltageDetector);
}

std::optional<double> TxPowerCalibrationCurve::correctedReflectedWattsForAdc(
    double adc, bool voltageDetector) const
{
    return interpolateAdcAnchors(m_points, adc, false, voltageDetector);
}

void TxPowerSampleWindow::add(double watts)
{
    if (std::isfinite(watts) && watts >= 0.0) {
        m_samples.push_back(watts);
        constexpr int kMaximumSamples = 50;
        if (m_samples.size() > kMaximumSamples) {
            m_samples.remove(0, m_samples.size() - kMaximumSamples);
        }
    }
}

void TxPowerSampleWindow::clear()
{
    m_samples.clear();
}

std::optional<double> TxPowerSampleWindow::stableMedian(
    int minimumSamples, double maximumRelativeSpread) const
{
    if (minimumSamples < 1 || m_samples.size() < minimumSamples
        || !std::isfinite(maximumRelativeSpread) || maximumRelativeSpread < 0.0) {
        return std::nullopt;
    }
    QVector<double> sorted = m_samples;
    std::sort(sorted.begin(), sorted.end());
    const int middle = sorted.size() / 2;
    const double median = sorted.size() % 2 == 0
        ? (sorted.at(middle - 1) + sorted.at(middle)) * 0.5
        : sorted.at(middle);
    const int lowIndex = sorted.size() / 10;
    const int highIndex = sorted.size() - 1 - lowIndex;
    const double spread = sorted.at(highIndex) - sorted.at(lowIndex);
    const double denominator = std::max(median, 0.2);
    if (spread / denominator > maximumRelativeSpread) {
        return std::nullopt;
    }
    return median;
}

std::optional<double> TxPowerSampleWindow::maximum(int minimumSamples) const
{
    if (minimumSamples < 1 || m_samples.size() < minimumSamples) {
        return std::nullopt;
    }
    return *std::max_element(m_samples.cbegin(), m_samples.cend());
}

std::optional<double> TxPowerSampleWindow::settledPeak(int minimumSamples) const
{
    if (minimumSamples < 2 || m_samples.size() < minimumSamples) {
        return std::nullopt;
    }
    QVector<double> sorted = m_samples;
    std::sort(sorted.begin(), sorted.end());
    // Ignore one isolated maximum while retaining the top of the repeatable
    // live-peak readings. With the normal eight-report window this is the
    // second-highest sample, not an average or a peak-hold value.
    return sorted.at(sorted.size() - 2);
}

} // namespace AetherSDR
