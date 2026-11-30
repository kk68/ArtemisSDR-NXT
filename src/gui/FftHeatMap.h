#pragma once

// The FFT trace heat-map palette, shared by the main panadapter and the
// mini-pan.
//
// Extracted from SpectrumWidget's paint so the two cannot drift: the mini-pan
// is a magnifier on the main trace, and a second copy of this ramp would mean
// the same signal rendering in two different colours at two zoom levels. One
// definition, one place to retune it.

#include <QColor>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <QJsonObject>

namespace AetherSDR::FftHeatMap {

struct Stop {
    float dbm{-120.0f};
    QColor color;
};

inline constexpr int kMaxGpuStops = 12;
inline constexpr auto kDefaultSpec =
    "-45:FFFFFF;-60:FFBEF0;-75:F05AE1;-90:8A55EB;"
    "-105:2886EB;-120:00C8CC;-135:00DE46";

// Stops retain their legacy absolute storage representation. The editor exposes
// stop - referenceFloor as dB offsets; rendering adds the selected live floor.
struct Anchor {
    enum Mode { Absolute, Auto, Manual };
    Mode mode{Absolute};
    double manualFloor{-135.0};
    double referenceFloor{-135.0};

    static bool validFloor(double value) {
        return std::isfinite(value) && value >= -250.0 && value <= 50.0;
    }
    static Anchor fromJson(const QJsonObject& json) {
        Anchor result;
        const QString mode = json.value("mode").toString();
        result.mode = mode == "auto" ? Auto : mode == "manual" ? Manual : Absolute;
        const double manual = json.value("manualFloor").toDouble(-135.0);
        const double reference = json.value("referenceFloor").toDouble(-135.0);
        if (validFloor(manual)) { result.manualFloor = manual; }
        if (validFloor(reference)) { result.referenceFloor = reference; }
        return result;
    }
    QJsonObject toJson() const {
        return {{"mode", mode == Auto ? "auto" : mode == Manual ? "manual" : "absolute"},
                {"manualFloor", manualFloor}, {"referenceFloor", referenceFloor}};
    }
    double offset(double liveFloor) const {
        if (mode == Absolute) { return 0.0; }
        const double floor = mode == Auto && validFloor(liveFloor) ? liveFloor : manualFloor;
        return floor - referenceFloor;
    }
};

inline QVector<Stop> effectiveStops(QVector<Stop> stops, const Anchor& anchor, double liveFloor)
{
    const float offset = static_cast<float>(anchor.offset(liveFloor));
    for (Stop& stop : stops) { stop.dbm += offset; }
    return stops;
}

// Time-based smoothing: the same settling rate at any FFT frame rate. Never
// persist this state. Reset when the source/band/antenna changes.
class FloorTracker {
public:
    void reset() { m_floor = -1000.0; }
    double value() const { return m_floor; }
    void observe(double floor, double elapsedSeconds) {
        if (!Anchor::validFloor(floor)) { return; }
        if (!Anchor::validFloor(m_floor)) { m_floor = floor; return; }
        const double alpha = -std::expm1(-std::clamp(elapsedSeconds, 0.0, 2.0));
        m_floor += alpha * (floor - m_floor);
    }
private:
    double m_floor{-1000.0};
};

inline QVector<Stop> defaultStops()
{
    return {{-45.0f, QColor("#FFFFFF")}, {-60.0f, QColor("#FFBEF0")},
            {-75.0f, QColor("#F05AE1")}, {-90.0f, QColor("#8A55EB")},
            {-105.0f, QColor("#2886EB")}, {-120.0f, QColor("#00C8CC")},
            {-135.0f, QColor("#00DE46")}};
}

inline QVector<Stop> parseStops(QStringView spec)
{
    QVector<Stop> result;
    const auto parts = spec.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QStringView part : parts) {
        const qsizetype colon = part.indexOf(QLatin1Char(':'));
        if (colon <= 0) continue;
        bool levelOk = false;
        const float level = part.left(colon).trimmed().toFloat(&levelOk);
        QString hex = part.mid(colon + 1).trimmed().toString();
        if (!hex.startsWith(QLatin1Char('#'))) hex.prepend(QLatin1Char('#'));
        const QColor color(hex);
        if (levelOk && std::isfinite(level) && color.isValid()) result.push_back({level, color});
    }
    if (result.size() < 2) return defaultStops();
    std::sort(result.begin(), result.end(), [](const Stop& a, const Stop& b) {
        return a.dbm > b.dbm;
    });
    if (result.size() > kMaxGpuStops) result.resize(kMaxGpuStops);
    return result;
}

inline QString serializeStops(QVector<Stop> stops)
{
    std::sort(stops.begin(), stops.end(), [](const Stop& a, const Stop& b) {
        return a.dbm > b.dbm;
    });
    QStringList parts;
    for (const Stop& stop : stops) {
        parts << QStringLiteral("%1:%2")
                     .arg(QString::number(stop.dbm, 'g', 7))
                     .arg(stop.color.name(QColor::HexRgb).mid(1).toUpper());
    }
    return parts.join(QLatin1Char(';'));
}

inline QColor heatColorDbm(const QVector<Stop>& stops, float dbm)
{
    if (stops.isEmpty()) return QColor(0, 222, 70);
    if (dbm >= stops.front().dbm) return stops.front().color;
    if (dbm <= stops.back().dbm) return stops.back().color;
    for (int i = 0; i + 1 < stops.size(); ++i) {
        if (dbm <= stops[i].dbm && dbm >= stops[i + 1].dbm) {
            const float t = (stops[i].dbm - dbm)
                / (stops[i].dbm - stops[i + 1].dbm);
            return QColor::fromRgbF(
                stops[i].color.redF() + t * (stops[i + 1].color.redF() - stops[i].color.redF()),
                stops[i].color.greenF() + t * (stops[i + 1].color.greenF() - stops[i].color.greenF()),
                stops[i].color.blueF() + t * (stops[i + 1].color.blueF() - stops[i].color.blueF()));
        }
    }
    return stops.back().color;
}

// ArtemisSDR-Next absolute-level heat map.  Unlike a normalized rainbow, the
// same RF level keeps the same colour when the operator changes HIGH/LOW.
inline QColor heatColorDbm(float dbm)
{
    struct Stop { float dbm; int r, g, b; };
    static constexpr Stop stops[] = {
        {-45.0f, 255, 255, 255}, {-60.0f, 255, 190, 240},
        {-75.0f, 240, 90, 225}, {-90.0f, 138, 85, 235},
        {-105.0f, 40, 134, 235}, {-120.0f, 0, 200, 204},
        {-135.0f, 0, 222, 70},
    };
    if (dbm >= stops[0].dbm) return QColor(stops[0].r, stops[0].g, stops[0].b);
    if (dbm <= stops[6].dbm) return QColor(stops[6].r, stops[6].g, stops[6].b);
    for (int i = 0; i < 6; ++i) {
        if (dbm <= stops[i].dbm && dbm >= stops[i + 1].dbm) {
            const float t = (stops[i].dbm - dbm) / (stops[i].dbm - stops[i + 1].dbm);
            return QColor::fromRgbF(
                (stops[i].r + t * (stops[i + 1].r - stops[i].r)) / 255.0f,
                (stops[i].g + t * (stops[i + 1].g - stops[i].g)) / 255.0f,
                (stops[i].b + t * (stops[i + 1].b - stops[i].b)) / 255.0f);
        }
    }
    return QColor(0, 222, 70);
}

inline QColor heatColor(float t) { return heatColorDbm(-135.0f + 90.0f * t); }

// Base of the per-column fill gradient — the dark blue the heat colour fades
// down to at the bottom of the trace.
inline QColor gradientBase(float fillAlpha)
{
    return QColor(0, 0, 77, static_cast<int>(255 * fillAlpha));
}

// Alpha weighting applied to the heat colour at the top of the fill gradient,
// relative to the operator's FFT Fill alpha.
inline constexpr float kTopAlphaScale = 0.3f;

} // namespace AetherSDR::FftHeatMap
