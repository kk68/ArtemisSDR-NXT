#pragma once
#include <QJsonObject>

#include "BandDefs.h"
#include "core/RadioSettingsScope.h"

#include <QObject>
#include <QMap>
#include <QString>

namespace AetherSDR {

// Snapshot of all per-band settings that should be saved/restored.
struct BandSnapshot {
    // Slice settings
    double  frequencyMhz{0.0};
    QString mode;
    QString rxAntenna;
    int     filterLow{0};
    int     filterHigh{0};
    QString agcMode;
    int     agcThreshold{0};
    int     tuningStepHz{500};

    // Panadapter/display settings (client-side only — bandwidth and center
    // are radio-authoritative and must NOT be saved/restored here)
    int    rfGain{0};
    int    preampStep{0};
    int    attenuatorStep{0};
    bool   wnbOn{false};
    int    wnbLevel{50};
    float  minDbm{-130.0f};
    float  maxDbm{-40.0f};
    float  spectrumFrac{0.40f};
    double panCenterMhz{0.0};
    double bandwidthMhz{0.3125};
    int    fftAverageMs{60};
    int    fftFps{25};
    bool   fftWeightedAverage{false};
    int    fftWindowAverageMs{0};
    int    fftFillAlphaPct{70};
    QString fftFillColor;
    QString fftLineColor;
    bool   fftHeatMap{true};
    QString fftHeatMapStops;
    QJsonObject fftHeatMapAnchor;
    int    peakLabelCount{10};
    float  fftLineWidth{1.0f};
    bool   panPeakHold{false};
    int    panPeakHoldMs{1000};
    int    panPeakDecayDbPerSec{6};
    int    waterfallGain{50};
    int    waterfallBlackLevel{15};
    bool   waterfallAutoBlack{true};
    int    waterfallAutoBlackOffset{50};
    bool   waterfallAutoBlackRadioSide{false};
    int    waterfallRate{100};
    int    waterfallScheme{0};
    bool   waterfallPeakHold{false};
    int    waterfallPeakHoldMs{100};
    int    waterfallPeakDecayDbPerSec{6};
    bool   waterfallPeakFill{true};
    bool   waterfallBlankerEnabled{false};
    float  waterfallBlankerThreshold{1.15f};
    int    waterfallBlankerMode{0};
    QString backgroundImage{QStringLiteral(":/bg-default.jpg")};
    int    backgroundOpacity{80};
    QString backgroundFillColor{QStringLiteral("#0a0a14")};
    bool   showGrid{true};
    int    gridSpacingKhz{0};
    int    scaleFontPt{8};
    bool   noiseFloorAuto{false};
    int    noiseFloorPosition{75};
    int    spectrumMode{0};
    int    dssFloorDepth{6};
    int    dssGain{70};
    int    dssRowSpan{96};

    bool isValid() const { return frequencyMhz > 0.0; }
};

// Manages per-band settings persistence.
// Stores a BandSnapshot for each band the user has visited.
class BandSettings : public QObject {
    Q_OBJECT

public:
    explicit BandSettings(QObject* parent = nullptr);

    // Frequency → band name lookup ("20m", "GEN", etc.)
    // Checks amateur band ranges; returns "GEN" if no match.
    static QString bandForFrequency(double freqMhz);

    // Band name → BandDef. Returns kGenBand if not found.
    static const BandDef& bandDef(const QString& name);

    // Save/load a single band's state in memory.
    void saveBandState(const QString& bandName, const BandSnapshot& snap);
    // Replace several band snapshots and commit the feature document once.
    // Used by whole-display clone so one click is one atomic store mutation.
    void saveBandStates(const QMap<QString, BandSnapshot>& states);
    BandSnapshot loadBandState(const QString& bandName) const;
    bool hasSavedState(const QString& bandName) const;

    // Selects the connected radio's feature document and loads its band map.
    void setScope(const RadioSettingsScope& scope);

    // Persist all in-memory state to disk (deprecated — see issue #9).
    void saveToFile() const;
    // Load from disk into memory.
    void loadFromFile();

    // Current band tracking.
    QString currentBand() const { return m_currentBand; }
    void setCurrentBand(const QString& band) { m_currentBand = band; }

private:
    QMap<QString, BandSnapshot> m_bandStates;
    QString m_currentBand;
    RadioSettingsScope m_scope;
};

} // namespace AetherSDR
