#pragma once

// Compact rolling waterfall for the MINI applet. It reuses a narrow slice of
// the main pan's existing FFT feed, so it creates no radio-side display or
// stream. The view remains centred on the receive passband and retains the
// carrier hairline, passband wash, span labels, and VFO readout.

#include <QString>
#include <QVector>
#include <QWidget>

namespace AetherSDR {

class MiniPanScope : public QWidget {
    Q_OBJECT
public:
    explicit MiniPanScope(QWidget* parent = nullptr);
    void updateSpectrum(const QVector<float>& binsDbm);
    void updateWaterfallLevels(const QVector<quint8>& levels);
    void setDbmRange(float minDbm, float maxDbm);
    void setWaterfallPalette(const QVector<QRgb>& palette);
    void setSpanKHz(double kHz);
    void setSignalBrightness(double gain);
    double signalBrightness() const { return m_signalBrightness; }
    void setVfoMhz(double mhz);
    QString readoutText() const;
    void setPassbandHz(int lowHz, int highHz);
    void setSliceId(int sliceId, const QString& perClientLetter = QString());
    int historyRowCount() const { return m_historyCount; }

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    static constexpr int kHistoryRows = 256;
    QVector<QVector<quint8>> m_history;
    QVector<QRgb> m_palette;
    int m_historyNext{0};
    int m_historyCount{0};
    double m_vfoMhz{0.0};
    float m_minDbm{-130.0f};
    float m_maxDbm{-40.0f};
    double m_spanKHz{10.0};
    double m_signalBrightness{1.75};
    int m_pbLoHz{0};
    int m_pbHiHz{0};
    int m_sliceId{0};
    QString m_sliceLetter;
};

} // namespace AetherSDR
