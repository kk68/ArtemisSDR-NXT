#pragma once

#include <QPointF>
#include <QColor>
#include <QVector>
#include <QWidget>

namespace AetherSDR {

struct SpectrumPeak {
    int index{0};
    float levelDbm{0.0f};
};

QVector<SpectrumPeak> selectStrongestSpectrumPeaks(
    const QVector<float>& levels,
    int count,
    int minimumSpacing,
    float minimumLevelDbm,
    float minimumProminenceDb);

// Resample the spectrum the same way Artemis does before finding labels.
// Unlike the display-trace resampler, this deliberately avoids bucket maxima
// and cubic interpolation, both of which can make a label jump between
// adjacent pixels when the winning FFT bin changes by a tiny amount.
QVector<float> resampleSpectrumForPeakLabels(
    const QVector<float>& levels,
    int targetPoints,
    double sourceScale = 1.0,
    double sourceOffset = 0.0,
    float outsideLevel = -1000.0f);

class SpectrumPeakLabelOverlay final : public QWidget
{
public:
    struct Label {
        QPointF peak;
        float levelDbm{0.0f};
    };

    explicit SpectrumPeakLabelOverlay(QWidget* parent = nullptr);
    void setGuideLineColors(const QColor& noise, const QColor& threshold, const QColor& hang);
    void setGuideLineWidths(double noise, double threshold, double hang);
    void setLabels(const QVector<Label>& labels);
    void setNoiseFloorGuide(float y, float levelDbm, bool visible);
    void setAgcGuides(float thresholdY, float thresholdDbm, bool thresholdVisible,
                      float hangY, float hangDbm, bool hangVisible);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QColor m_noiseColor;
    QColor m_thresholdColor;
    QColor m_hangColor;
    double m_noiseWidth{1.8};
    double m_thresholdWidth{1.4};
    double m_hangWidth{1.4};
    QVector<Label> m_labels;
    float m_noiseFloorY{0.0f};
    float m_noiseFloorDbm{-1000.0f};
    bool m_noiseFloorVisible{false};
    float m_agcThresholdY{0.0f};
    float m_agcThresholdDbm{-1000.0f};
    float m_agcHangY{0.0f};
    float m_agcHangDbm{-1000.0f};
    bool m_agcThresholdVisible{false};
    bool m_agcHangVisible{false};
};

} // namespace AetherSDR
