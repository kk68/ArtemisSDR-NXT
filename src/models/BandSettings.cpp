#include "BandSettings.h"

#include <algorithm>
#include <cstring>
#include <QJsonObject>

namespace AetherSDR {

BandSettings::BandSettings(QObject* parent)
    : QObject(parent)
{
}

QString BandSettings::bandForFrequency(double freqMhz)
{
    for (int i = 0; i < kBandCount; ++i) {
        if (freqMhz >= kBands[i].lowMhz && freqMhz <= kBands[i].highMhz)
            return QString::fromLatin1(kBands[i].name);
    }
    return QStringLiteral("GEN");
}

const BandDef& BandSettings::bandDef(const QString& name)
{
    if (name == "WWV") return kWwvBand;
    for (int i = 0; i < kBandCount; ++i) {
        if (name == QLatin1String(kBands[i].name))
            return kBands[i];
    }
    return kGenBand;
}

void BandSettings::saveBandState(const QString& bandName, const BandSnapshot& snap)
{
    m_bandStates[bandName] = snap;
    saveToFile();
}

void BandSettings::saveBandStates(const QMap<QString, BandSnapshot>& states)
{
    for (auto it = states.cbegin(); it != states.cend(); ++it) {
        m_bandStates[it.key()] = it.value();
    }
    saveToFile();
}

BandSnapshot BandSettings::loadBandState(const QString& bandName) const
{
    if (m_bandStates.contains(bandName))
        return m_bandStates[bandName];

    // Return defaults from band definition
    const auto& def = bandDef(bandName);
    BandSnapshot snap;
    snap.frequencyMhz    = def.defaultFreqMhz;
    snap.mode            = QString::fromLatin1(def.defaultMode);
    snap.minDbm          = -130.0f;
    snap.maxDbm          = -40.0f;
    snap.spectrumFrac    = 0.40f;
    return snap;
}

bool BandSettings::hasSavedState(const QString& bandName) const
{
    return m_bandStates.contains(bandName);
}

void BandSettings::saveToFile() const
{
    if (!m_scope.isValid()) return;
    QJsonObject bands;
    for (auto it = m_bandStates.cbegin(); it != m_bandStates.cend(); ++it) {
        const BandSnapshot& s = it.value();
        QJsonObject o;
        o.insert("frequencyMhz", s.frequencyMhz); o.insert("mode", s.mode);
        o.insert("rxAntenna", s.rxAntenna); o.insert("filterLow", s.filterLow);
        o.insert("filterHigh", s.filterHigh); o.insert("agcMode", s.agcMode);
        o.insert("agcThreshold", s.agcThreshold); o.insert("tuningStepHz", s.tuningStepHz);
        o.insert("rfGain", s.rfGain); o.insert("preampStep", s.preampStep);
        o.insert("attenuatorStep", s.attenuatorStep); o.insert("wnbOn", s.wnbOn);
        o.insert("wnbLevel", s.wnbLevel); o.insert("minDbm", s.minDbm);
        o.insert("maxDbm", s.maxDbm); o.insert("spectrumFrac", s.spectrumFrac);
        o.insert("panCenterMhz", s.panCenterMhz); o.insert("bandwidthMhz", s.bandwidthMhz);
        o.insert("fftAverageMs", s.fftAverageMs); o.insert("fftFps", s.fftFps);
        o.insert("fftWeightedAverage", s.fftWeightedAverage);
        o.insert("fftWindowAverageMs", s.fftWindowAverageMs);
        o.insert("fftFillAlphaPct", s.fftFillAlphaPct);
        o.insert("fftFillColor", s.fftFillColor); o.insert("fftLineColor", s.fftLineColor);
        o.insert("fftHeatMap", s.fftHeatMap); o.insert("fftHeatMapStops", s.fftHeatMapStops);
        o.insert("fftHeatMapAnchor", s.fftHeatMapAnchor);
        o.insert("peakLabelCount", s.peakLabelCount);
        o.insert("fftLineWidth", s.fftLineWidth); o.insert("panPeakHold", s.panPeakHold);
        o.insert("panPeakHoldMs", s.panPeakHoldMs);
        o.insert("panPeakDecayDbPerSec", s.panPeakDecayDbPerSec);
        o.insert("waterfallGain", s.waterfallGain);
        o.insert("waterfallBlackLevel", s.waterfallBlackLevel);
        o.insert("waterfallAutoBlack", s.waterfallAutoBlack);
        o.insert("waterfallAutoBlackOffset", s.waterfallAutoBlackOffset);
        o.insert("waterfallAutoBlackRadioSide", s.waterfallAutoBlackRadioSide);
        o.insert("waterfallRate", s.waterfallRate); o.insert("waterfallScheme", s.waterfallScheme);
        o.insert("waterfallPeakHold", s.waterfallPeakHold);
        o.insert("waterfallPeakHoldMs", s.waterfallPeakHoldMs);
        o.insert("waterfallPeakDecayDbPerSec", s.waterfallPeakDecayDbPerSec);
        o.insert("waterfallPeakFill", s.waterfallPeakFill);
        o.insert("waterfallBlankerEnabled", s.waterfallBlankerEnabled);
        o.insert("waterfallBlankerThreshold", s.waterfallBlankerThreshold);
        o.insert("waterfallBlankerMode", s.waterfallBlankerMode);
        o.insert("backgroundImage", s.backgroundImage);
        o.insert("backgroundOpacity", s.backgroundOpacity);
        o.insert("backgroundFillColor", s.backgroundFillColor);
        o.insert("showGrid", s.showGrid); o.insert("gridSpacingKhz", s.gridSpacingKhz);
        o.insert("scaleFontPt", s.scaleFontPt);
        o.insert("noiseFloorAuto", s.noiseFloorAuto);
        o.insert("noiseFloorPosition", s.noiseFloorPosition);
        o.insert("spectrumMode", s.spectrumMode);
        o.insert("dssFloorDepth", s.dssFloorDepth); o.insert("dssGain", s.dssGain);
        o.insert("dssRowSpan", s.dssRowSpan);
        bands.insert(it.key(), o);
    }
    m_scope.setFeature(QStringLiteral("BandMemories"), 1,
                       QJsonObject{{QStringLiteral("bands"), bands}});
}

void BandSettings::loadFromFile()
{
    m_bandStates.clear();
    if (!m_scope.isValid()) return;
    const QJsonObject bands = m_scope.feature(QStringLiteral("BandMemories"))
                                  .value(QStringLiteral("bands")).toObject();
    for (auto it = bands.begin(); it != bands.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        BandSnapshot s;
        s.frequencyMhz=o.value("frequencyMhz").toDouble(); s.mode=o.value("mode").toString();
        s.rxAntenna=o.value("rxAntenna").toString(); s.filterLow=o.value("filterLow").toInt();
        s.filterHigh=o.value("filterHigh").toInt(); s.agcMode=o.value("agcMode").toString();
        s.agcThreshold=o.value("agcThreshold").toInt(); s.tuningStepHz=o.value("tuningStepHz").toInt(500);
        s.rfGain=o.value("rfGain").toInt(); s.preampStep=o.value("preampStep").toInt();
        s.attenuatorStep=o.value("attenuatorStep").toInt(); s.wnbOn=o.value("wnbOn").toBool();
        s.wnbLevel=o.value("wnbLevel").toInt(50); s.minDbm=float(o.value("minDbm").toDouble(-130));
        s.maxDbm=float(o.value("maxDbm").toDouble(-40)); s.spectrumFrac=float(o.value("spectrumFrac").toDouble(.4));
        s.panCenterMhz=o.value("panCenterMhz").toDouble(); s.bandwidthMhz=o.value("bandwidthMhz").toDouble(.3125);
        s.fftAverageMs=o.value("fftAverageMs").toInt(60); s.fftFps=o.value("fftFps").toInt(25);
        s.fftWeightedAverage=o.value("fftWeightedAverage").toBool();
        s.fftWindowAverageMs=o.value("fftWindowAverageMs").toInt(0);
        s.fftFillAlphaPct=o.value("fftFillAlphaPct").toInt(70);
        s.fftFillColor=o.value("fftFillColor").toString(); s.fftLineColor=o.value("fftLineColor").toString();
        s.fftHeatMap=o.value("fftHeatMap").toBool(true); s.fftHeatMapStops=o.value("fftHeatMapStops").toString();
        s.fftHeatMapAnchor=o.value("fftHeatMapAnchor").toObject();
        s.peakLabelCount=std::clamp(o.value("peakLabelCount").toInt(10), 0, 10);
        s.fftLineWidth=float(o.value("fftLineWidth").toDouble(1.0));
        s.panPeakHold=o.value("panPeakHold").toBool(); s.panPeakHoldMs=o.value("panPeakHoldMs").toInt(1000);
        s.panPeakDecayDbPerSec=o.value("panPeakDecayDbPerSec").toInt(6);
        s.waterfallGain=o.value("waterfallGain").toInt(50);
        s.waterfallBlackLevel=o.value("waterfallBlackLevel").toInt(15);
        s.waterfallAutoBlack=o.value("waterfallAutoBlack").toBool(true);
        s.waterfallAutoBlackOffset=o.value("waterfallAutoBlackOffset").toInt(50);
        s.waterfallAutoBlackRadioSide=o.value("waterfallAutoBlackRadioSide").toBool(false);
        s.waterfallRate=o.value("waterfallRate").toInt(100);
        s.waterfallScheme=o.value("waterfallScheme").toInt();
        s.waterfallPeakHold=o.value("waterfallPeakHold").toBool();
        s.waterfallPeakHoldMs=o.value("waterfallPeakHoldMs").toInt(100);
        s.waterfallPeakDecayDbPerSec=o.value("waterfallPeakDecayDbPerSec").toInt(6);
        s.waterfallPeakFill=o.value("waterfallPeakFill").toBool(true);
        s.waterfallBlankerEnabled=o.value("waterfallBlankerEnabled").toBool(false);
        s.waterfallBlankerThreshold=float(o.value("waterfallBlankerThreshold").toDouble(1.15));
        s.waterfallBlankerMode=o.value("waterfallBlankerMode").toInt(0);
        s.backgroundImage=o.value("backgroundImage").toString(QStringLiteral(":/bg-default.jpg"));
        s.backgroundOpacity=o.value("backgroundOpacity").toInt(80);
        s.backgroundFillColor=o.value("backgroundFillColor").toString(QStringLiteral("#0a0a14"));
        s.showGrid=o.value("showGrid").toBool(true); s.gridSpacingKhz=o.value("gridSpacingKhz").toInt();
        s.scaleFontPt=o.value("scaleFontPt").toInt(8);
        s.noiseFloorAuto=o.value("noiseFloorAuto").toBool();
        s.noiseFloorPosition=o.value("noiseFloorPosition").toInt(75);
        s.spectrumMode=o.value("spectrumMode").toInt();
        s.dssFloorDepth=o.value("dssFloorDepth").toInt(6); s.dssGain=o.value("dssGain").toInt(70);
        s.dssRowSpan=o.value("dssRowSpan").toInt(96);
        if (s.isValid()) m_bandStates.insert(it.key(), s);
    }
}

void BandSettings::setScope(const RadioSettingsScope& scope)
{
    if (m_scope.family() == scope.family() && m_scope.radioId() == scope.radioId()) return;
    m_scope = scope;
    loadFromFile();
}

} // namespace AetherSDR
