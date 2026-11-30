#include "core/MiniPanSettings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QString>

#include <cmath>

namespace AetherSDR {

namespace {
const QString kMiniPanKey = QStringLiteral("MiniPan");
const QString kSpanField  = QStringLiteral("spanKHz");
const QString kBrightnessField = QStringLiteral("signalBrightness");

bool validBrightness(double gain)
{
    return std::isfinite(gain)
        && (gain == MiniPanSettings::kBrightnessNormal
            || gain == MiniPanSettings::kBrightnessBright
            || gain == MiniPanSettings::kBrightnessBrighter
            || gain == MiniPanSettings::kBrightnessMaximum);
}
} // namespace

QJsonObject MiniPanSettings::readObj()
{
    const QString json =
        AppSettings::instance().value(kMiniPanKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void MiniPanSettings::write(const QJsonObject& o)
{
    auto& s = AppSettings::instance();
    s.setValue(kMiniPanKey,
               QString::fromUtf8(
                   QJsonDocument(o).toJson(QJsonDocument::Compact)));
    s.save();
}

double MiniPanSettings::spanKHz()
{
    const double v = readObj().value(kSpanField).toDouble(kSpanNarrowKHz);
    // Only the three spans the UI offers are legal; a hand-edited or
    // future-version value falls back to the narrow default rather than
    // asking the radio for a span it may refuse.
    if (v == kSpanTightKHz || v == kSpanNarrowKHz || v == kSpanWideKHz) {
        return v;
    }
    return kSpanNarrowKHz;
}

void MiniPanSettings::setSpanKHz(double kHz)
{
    QJsonObject o = readObj();
    const bool valid = std::isfinite(kHz)
        && (kHz == kSpanTightKHz || kHz == kSpanNarrowKHz
            || kHz == kSpanWideKHz);
    o[kSpanField] = valid ? kHz : kSpanNarrowKHz;
    write(o);
}

double MiniPanSettings::signalBrightness()
{
    const double gain = readObj().value(kBrightnessField)
                            .toDouble(kBrightnessBrighter);
    return validBrightness(gain) ? gain : kBrightnessBrighter;
}

void MiniPanSettings::setSignalBrightness(double gain)
{
    QJsonObject o = readObj();
    o[kBrightnessField] = validBrightness(gain) ? gain
                                                 : kBrightnessBrighter;
    write(o);
}

} // namespace AetherSDR
