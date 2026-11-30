// =================================================================
// src/gui/DiversityApplet.h  (AetherSunSDR)
// =================================================================
// Diversity receive (ANAN, two ADCs): the side-panel applet that tunes the
// combiner. The radio streams the same frequency from both ADCs as a
// synced DDC pair; the backend adds the second stream to the first with a
// gain and a phase (pihpsdr rx_add_div_iq_samples, Thetis divEXT), and
// this applet is where the operator drags that gain/phase until a noise
// source nulls.
//
// Thetis' Diversity window is the model: a polar "radar" picker (radius =
// relative gain, angle = phase) with the numbers under it. Coarse/fine
// sliders cover keyboard and wheel use. Verbs: anan.diversity {enabled,
// gainDb, phaseDeg, reference}; status arrives on
// RadioModel::backendExtensionResult under kDiversityStatusId.
// =================================================================
#pragma once

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;

namespace AetherSDR {

class RadioModel;

// The polar picker: drag the dot; radius 0..2 is the second stream's
// relative amplitude (1.0 = equal to the reference), angle its phase.
class DiversityPicker : public QWidget {
    Q_OBJECT
public:
    explicit DiversityPicker(QWidget* parent = nullptr);
    void setValue(double gainDb, double phaseDeg);
    [[nodiscard]] double gainDb() const noexcept { return m_gainDb; }
    [[nodiscard]] double phaseDeg() const noexcept { return m_phaseDeg; }
    [[nodiscard]] QSize sizeHint() const override { return {180, 180}; }
    [[nodiscard]] QSize minimumSizeHint() const override { return {120, 120}; }
    static constexpr double kMinGainDb = -27.0;   // pihpsdr diversity_menu range
    static constexpr double kMaxGainDb = 27.0;
    static constexpr double kMaxRadius = 2.0;     // Thetis picRadar: r clamps at 2

signals:
    void valueChanged(double gainDb, double phaseDeg);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    void pick(const QPointF& pos);
    double m_gainDb = 0.0;
    double m_phaseDeg = 0.0;
};

class DiversityApplet : public QWidget {
    Q_OBJECT
public:
    static constexpr quint64 kDiversityStatusId = 0x44490001;   // "DI" + 1

    explicit DiversityApplet(QWidget* parent = nullptr);
    void setRadioModel(RadioModel* model);
    [[nodiscard]] bool enabled() const noexcept { return m_enabled; }

signals:
    void enabledChanged(bool on);

private:
    void send(const QVariantMap& fields);
    void applyStatus(const QVariantMap& status);
    void syncControls();

    RadioModel* m_radioModel = nullptr;
    bool m_updating = false;
    bool m_enabled = false;
    double m_gainDb = 0.0;
    double m_phaseDeg = 0.0;
    int m_reference = 0;

    QPushButton* m_enableBtn = nullptr;
    QComboBox* m_referenceBox = nullptr;
    DiversityPicker* m_picker = nullptr;
    QSlider* m_gainSlider = nullptr;     // 0.5 dB steps, x2
    QSlider* m_phaseSlider = nullptr;    // 1 degree steps
    QLabel* m_gainLabel = nullptr;
    QLabel* m_phaseLabel = nullptr;
    QLabel* m_status = nullptr;
};

} // namespace AetherSDR
