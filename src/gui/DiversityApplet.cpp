// =================================================================
// src/gui/DiversityApplet.cpp  (AetherSunSDR)
// =================================================================
// See DiversityApplet.h.
// =================================================================

#include "DiversityApplet.h"

#include "core/ThemeManager.h"
#include "models/RadioModel.h"

#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>
#include <QVariantMap>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

// ── DiversityPicker ─────────────────────────────────────────────────────────

DiversityPicker::DiversityPicker(QWidget* parent) : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setCursor(Qt::CrossCursor);
    setToolTip("Drag: radius is the second antenna's relative gain (ring = equal), "
               "angle its phase. Wheel: fine phase.");
    setAccessibleName("Diversity gain and phase picker");
}

void DiversityPicker::setValue(double gainDb, double phaseDeg)
{
    m_gainDb = std::clamp(gainDb, kMinGainDb, kMaxGainDb);
    m_phaseDeg = std::remainder(phaseDeg, 360.0);
    update();
}

void DiversityPicker::pick(const QPointF& pos)
{
    const double size = std::min(width(), height());
    const double cx = width() / 2.0, cy = height() / 2.0;
    const double unit = size / 2.0 / kMaxRadius;   // pixels per 1.0 of radius
    const double dx = (pos.x() - cx) / unit;
    const double dy = (cy - pos.y()) / unit;       // y up
    const double r = std::min(std::hypot(dx, dy), kMaxRadius);
    const double gain = r > 0.0 ? 20.0 * std::log10(r) : kMinGainDb;
    const double phase = std::atan2(dy, dx) * 180.0 / std::numbers::pi;
    setValue(gain, phase);
    emit valueChanged(m_gainDb, m_phaseDeg);
}

void DiversityPicker::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) pick(e->position());
}

void DiversityPicker::mouseMoveEvent(QMouseEvent* e)
{
    if (e->buttons() & Qt::LeftButton) pick(e->position());
}

void DiversityPicker::wheelEvent(QWheelEvent* e)
{
    const int steps = e->angleDelta().y() / 120;
    if (steps == 0) return;
    setValue(m_gainDb, m_phaseDeg + steps);
    emit valueChanged(m_gainDb, m_phaseDeg);
    e->accept();
}

void DiversityPicker::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double size = std::min(width(), height());
    const QPointF c(width() / 2.0, height() / 2.0);
    const double unit = size / 2.0 / kMaxRadius;
    const QColor grid = palette().color(QPalette::Mid);
    const QColor text = palette().color(QPalette::Text);
    const QColor accent = ThemeManager::instance().color(QStringLiteral("color.accent"));

    p.fillRect(rect(), palette().color(QPalette::Base));
    p.setPen(QPen(grid, 1));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(c, unit * kMaxRadius - 1, unit * kMaxRadius - 1);   // r = 2
    p.drawEllipse(c, unit, unit);                                     // r = 1, equal gain
    p.drawEllipse(c, unit * 0.5, unit * 0.5);                         // r = 0.5, -6 dB
    p.drawLine(QPointF(c.x() - unit * kMaxRadius, c.y()), QPointF(c.x() + unit * kMaxRadius, c.y()));
    p.drawLine(QPointF(c.x(), c.y() - unit * kMaxRadius), QPointF(c.x(), c.y() + unit * kMaxRadius));
    p.setPen(text);
    p.setFont(QFont(font().family(), 7));
    p.drawText(QRectF(c.x() + unit + 2, c.y() - 12, 40, 12), Qt::AlignLeft, QStringLiteral("0 dB"));
    p.drawText(QRectF(c.x() + unit * kMaxRadius - 30, c.y() + 2, 28, 12), Qt::AlignRight, QStringLiteral("0°"));
    p.drawText(QRectF(c.x() - 20, c.y() - unit * kMaxRadius + 1, 40, 12), Qt::AlignHCenter, QStringLiteral("90°"));

    const double r = std::pow(10.0, m_gainDb / 20.0);
    const double a = m_phaseDeg * std::numbers::pi / 180.0;
    const QPointF dot(c.x() + unit * r * std::cos(a), c.y() - unit * r * std::sin(a));
    p.setPen(QPen(accent, 1));
    p.drawLine(c, dot);
    p.setBrush(accent);
    p.drawEllipse(dot, 5, 5);
}

// ── DiversityApplet ─────────────────────────────────────────────────────────

DiversityApplet::DiversityApplet(QWidget* parent) : QWidget(parent)
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    auto* top = new QGridLayout;
    top->setHorizontalSpacing(6);
    m_enableBtn = new QPushButton("Enabled");
    m_enableBtn->setCheckable(true);
    m_enableBtn->setFixedHeight(22);
    m_enableBtn->setAccessibleName("Diversity enable");
    m_enableBtn->setToolTip("Combine both antennas (ADC0 and ADC1) on the receive frequency");
    ThemeManager::instance().applyStyleSheet(m_enableBtn,
        "QPushButton { font-size: 10px; font-weight: bold; }"
        "QPushButton:checked { background: {{color.accent.success}}; color: #ffffff; }");
    top->addWidget(m_enableBtn, 0, 0);
    m_referenceBox = new QComboBox;
    m_referenceBox->addItem("Ref ADC0 (ANT)", 0);
    m_referenceBox->addItem("Ref ADC1 (RX2 IN)", 1);
    m_referenceBox->setToolTip("Which antenna is the reference; the other is scaled and rotated onto it");
    m_referenceBox->setAccessibleName("Diversity reference antenna");
    top->addWidget(m_referenceBox, 0, 1);
    root->addLayout(top);

    m_picker = new DiversityPicker;
    root->addWidget(m_picker, 1);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(2);
    auto* gainCaption = new QLabel("Gain");
    m_gainSlider = new QSlider(Qt::Horizontal);
    m_gainSlider->setRange(static_cast<int>(DiversityPicker::kMinGainDb * 2),
                           static_cast<int>(DiversityPicker::kMaxGainDb * 2));
    m_gainSlider->setSingleStep(1);
    m_gainSlider->setPageStep(4);
    m_gainSlider->setAccessibleName("Diversity gain, dB");
    m_gainLabel = new QLabel("0.0 dB");
    m_gainLabel->setFixedWidth(52);
    m_gainLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto* phaseCaption = new QLabel("Phase");
    m_phaseSlider = new QSlider(Qt::Horizontal);
    m_phaseSlider->setRange(-180, 180);
    m_phaseSlider->setSingleStep(1);
    m_phaseSlider->setPageStep(10);
    m_phaseSlider->setAccessibleName("Diversity phase, degrees");
    m_phaseLabel = new QLabel("0°");
    m_phaseLabel->setFixedWidth(52);
    m_phaseLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    for (QLabel* l : {gainCaption, phaseCaption, m_gainLabel, m_phaseLabel}) {
        ThemeManager::instance().applyStyleSheet(l, "QLabel { color: {{color.text.primary}}; font-size: 10px; }");
    }
    grid->addWidget(gainCaption, 0, 0);
    grid->addWidget(m_gainSlider, 0, 1);
    grid->addWidget(m_gainLabel, 0, 2);
    grid->addWidget(phaseCaption, 1, 0);
    grid->addWidget(m_phaseSlider, 1, 1);
    grid->addWidget(m_phaseLabel, 1, 2);
    root->addLayout(grid);

    m_status = new QLabel("Diversity off");
    ThemeManager::instance().applyStyleSheet(m_status, "QLabel { color: {{color.text.secondary}}; font-size: 10px; }");
    m_status->setWordWrap(true);
    root->addWidget(m_status);

    connect(m_enableBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updating) return;
        send({{QStringLiteral("enabled"), on}});
    });
    connect(m_referenceBox, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (m_updating) return;
        send({{QStringLiteral("reference"), m_referenceBox->itemData(idx).toInt()}});
    });
    connect(m_picker, &DiversityPicker::valueChanged, this, [this](double gain, double phase) {
        if (m_updating) return;
        send({{QStringLiteral("gainDb"), gain}, {QStringLiteral("phaseDeg"), phase}});
    });
    connect(m_gainSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_updating) return;
        send({{QStringLiteral("gainDb"), v / 2.0}});
    });
    connect(m_phaseSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_updating) return;
        send({{QStringLiteral("phaseDeg"), static_cast<double>(v)}});
    });
    syncControls();
}

void DiversityApplet::setRadioModel(RadioModel* model)
{
    if (m_radioModel) disconnect(m_radioModel, nullptr, this, nullptr);
    m_radioModel = model;
    if (!m_radioModel) return;
    connect(m_radioModel, &RadioModel::backendExtensionResult, this,
            [this](quint64 id, const QVariant& value) {
        if (id != kDiversityStatusId || !value.canConvert<QVariantMap>()) return;
        applyStatus(value.toMap());
    });
    // Ask again on every connect. At wiring time there is no backend yet, so
    // the query below reaches nothing, and the backend's restore path applies
    // a saved "enabled" without anyone asking: this panel and the DIV button
    // then showed off while the radio was combining both antennas. Disconnect
    // clears the local picture so the next radio never inherits it.
    connect(m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (connected) {
            m_radioModel->invokeBackendExtension(QStringLiteral("anan"), QStringLiteral("diversityQuery"),
                                                 kDiversityStatusId, QVariant());
            return;
        }
        const bool wasEnabled = m_enabled;
        m_enabled = false;
        syncControls();
        if (wasEnabled) emit enabledChanged(false);
    });
    m_radioModel->invokeBackendExtension(QStringLiteral("anan"), QStringLiteral("diversityQuery"),
                                         kDiversityStatusId, QVariant());
}

void DiversityApplet::send(const QVariantMap& fields)
{
    if (!m_radioModel) return;
    // Optimistic local state so the picker and sliders track each other
    // before the backend echoes; the echo wins if it differs.
    if (fields.contains(QStringLiteral("gainDb"))) m_gainDb = fields.value(QStringLiteral("gainDb")).toDouble();
    if (fields.contains(QStringLiteral("phaseDeg"))) m_phaseDeg = fields.value(QStringLiteral("phaseDeg")).toDouble();
    if (fields.contains(QStringLiteral("enabled"))) m_enabled = fields.value(QStringLiteral("enabled")).toBool();
    if (fields.contains(QStringLiteral("reference"))) m_reference = fields.value(QStringLiteral("reference")).toInt();
    syncControls();
    m_radioModel->invokeBackendExtension(QStringLiteral("anan"), QStringLiteral("diversity"), 0, fields);
}

void DiversityApplet::applyStatus(const QVariantMap& st)
{
    const bool wasEnabled = m_enabled;
    m_enabled = st.value(QStringLiteral("enabled")).toBool();
    m_gainDb = st.value(QStringLiteral("gainDb")).toDouble();
    m_phaseDeg = st.value(QStringLiteral("phaseDeg")).toDouble();
    m_reference = st.value(QStringLiteral("reference")).toInt();
    syncControls();
    if (wasEnabled != m_enabled) emit enabledChanged(m_enabled);
}

void DiversityApplet::syncControls()
{
    m_updating = true;
    m_enableBtn->setChecked(m_enabled);
    m_referenceBox->setCurrentIndex(std::max(0, m_referenceBox->findData(m_reference)));
    m_picker->setValue(m_gainDb, m_phaseDeg);
    m_gainSlider->setValue(qRound(m_gainDb * 2.0));
    m_phaseSlider->setValue(qRound(m_phaseDeg));
    m_gainLabel->setText(QStringLiteral("%1 dB").arg(m_gainDb, 0, 'f', 1));
    m_phaseLabel->setText(QStringLiteral("%1°").arg(qRound(m_phaseDeg)));
    m_status->setText(m_enabled
        ? QStringLiteral("Diversity on: %1 + %2 dB ∠ %3° × %4")
              .arg(m_reference == 1 ? QStringLiteral("RX2 IN") : QStringLiteral("ANT"))
              .arg(m_gainDb, 0, 'f', 1).arg(qRound(m_phaseDeg))
              .arg(m_reference == 1 ? QStringLiteral("ANT") : QStringLiteral("RX2 IN"))
        : QStringLiteral("Diversity off. Second antenna on RX2 IN (ADC1); drag the dot until the noise nulls."));
    m_updating = false;
}

} // namespace AetherSDR
