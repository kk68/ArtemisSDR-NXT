#include "core/TxPowerCalibration.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>

namespace AetherSDR {
namespace {
constexpr auto kFeatureName = "txPowerCalibration";
constexpr int kSchemaVersion = 4;

QJsonObject bandsToJson(const QMap<QString, TxPowerCalibrationCurve>& curves)
{
    QJsonObject bands;
    for (auto it = curves.cbegin(); it != curves.cend(); ++it) {
        if (!it.value().isUsable()) {
            continue;
        }
        QJsonArray points;
        for (const TxPowerCalibrationPoint& point : it.value().points()) {
            QJsonObject value;
            value.insert(QStringLiteral("drivePercent"), point.drivePercent);
            value.insert(QStringLiteral("measuredWatts"), point.measuredWatts);
            value.insert(QStringLiteral("measuredSwr"), point.measuredSwr);
            value.insert(QStringLiteral("radioMeterWatts"), point.radioMeterWatts);
            value.insert(QStringLiteral("radioForwardAdc"), point.radioForwardAdc);
            value.insert(QStringLiteral("radioReverseAdc"), point.radioReverseAdc);
            points.append(value);
        }
        bands.insert(it.key(), points);
    }
    return bands;
}

std::optional<QMap<QString, TxPowerCalibrationCurve>> curvesFromBands(
    const QJsonObject& bands, QString* error)
{
    QMap<QString, TxPowerCalibrationCurve> curves;
    for (auto it = bands.begin(); it != bands.end(); ++it) {
        if (!it.value().isArray()) {
            if (error) {
                *error = QStringLiteral("Band %1 does not contain a point list").arg(it.key());
            }
            return std::nullopt;
        }
        QVector<TxPowerCalibrationPoint> points;
        for (const QJsonValue value : it.value().toArray()) {
            if (!value.isObject()) {
                if (error) {
                    *error = QStringLiteral("Band %1 contains an invalid point").arg(it.key());
                }
                return std::nullopt;
            }
            const QJsonObject point = value.toObject();
            points.push_back({point.value(QStringLiteral("drivePercent")).toInt(-1),
                              point.value(QStringLiteral("measuredWatts")).toDouble(-1.0),
                              point.value(QStringLiteral("measuredSwr")).toDouble(1.0),
                              point.value(QStringLiteral("radioMeterWatts")).toDouble(-1.0),
                              point.value(QStringLiteral("radioForwardAdc")).toDouble(-1.0),
                              point.value(QStringLiteral("radioReverseAdc")).toDouble(-1.0)});
        }
        TxPowerCalibrationCurve curve;
        QString curveError;
        if (!curve.setPoints(std::move(points), &curveError) || !curve.isUsable()) {
            if (error) {
                *error = QStringLiteral("Band %1: %2").arg(it.key(), curveError);
            }
            return std::nullopt;
        }
        curves.insert(it.key(), std::move(curve));
    }
    if (curves.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The profile contains no usable calibration curves");
        }
        return std::nullopt;
    }
    return curves;
}
}

QMap<QString, TxPowerCalibrationCurve> TxPowerCalibrationStore::load(
    const RadioSettingsScope& scope)
{
    int schemaVersion = 0;
    const QJsonObject document = scope.feature(QString::fromLatin1(kFeatureName),
                                               &schemaVersion);
    if (schemaVersion < 1 || schemaVersion > kSchemaVersion) {
        // Field-tested SunSDR2 DX family baseline. A radio-scoped or
        // family-scoped saved curve always wins; this is only the clean-install
        // fallback and therefore travels identically on every platform.
        if (scope.family() == QLatin1String("sunsdr2dx")) {
            QFile standard(QStringLiteral(
                ":/calibration/sunsdr2dx-standard-power-calibration.json"));
            if (standard.open(QIODevice::ReadOnly)) {
                const QJsonDocument bundled = QJsonDocument::fromJson(standard.readAll());
                if (bundled.isObject()) {
                    return curvesFromBands(
                        bundled.object().value(QStringLiteral("bands")).toObject(), nullptr)
                        .value_or(QMap<QString, TxPowerCalibrationCurve>{});
                }
            }
        }
        return {};
    }
    const QJsonObject bands = document.value(QStringLiteral("bands")).toObject();
    return curvesFromBands(bands, nullptr).value_or(
        QMap<QString, TxPowerCalibrationCurve>{});
}

bool TxPowerCalibrationStore::save(
    const RadioSettingsScope& scope,
    const QMap<QString, TxPowerCalibrationCurve>& curves)
{
    QJsonObject document;
    document.insert(QStringLiteral("bands"), bandsToJson(curves));
    return scope.setFeature(QString::fromLatin1(kFeatureName), kSchemaVersion, document);
}

QJsonObject TxPowerCalibrationStore::exportDocument(
    const QMap<QString, TxPowerCalibrationCurve>& curves)
{
    QJsonObject document;
    document.insert(QStringLiteral("format"),
                    QStringLiteral("AetherSDR.txPowerCalibration"));
    document.insert(QStringLiteral("schemaVersion"), kSchemaVersion);
    document.insert(QStringLiteral("bands"), bandsToJson(curves));
    return document;
}

std::optional<QMap<QString, TxPowerCalibrationCurve>>
TxPowerCalibrationStore::importDocument(const QJsonObject& document, QString* error)
{
    if (document.value(QStringLiteral("format")).toString()
            != QStringLiteral("AetherSDR.txPowerCalibration")) {
        if (error) {
            *error = QStringLiteral("This is not an ArtemisSDR-NXT power-calibration profile");
        }
        return std::nullopt;
    }
    const int version = document.value(QStringLiteral("schemaVersion")).toInt(-1);
    if (version < 1 || version > kSchemaVersion) {
        if (error) {
            *error = QStringLiteral("Unsupported calibration schema version %1").arg(version);
        }
        return std::nullopt;
    }
    return curvesFromBands(document.value(QStringLiteral("bands")).toObject(), error);
}

} // namespace AetherSDR
