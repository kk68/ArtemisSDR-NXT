#include "HostNoiseReductionWidget.h"
#include "models/SliceModel.h"
#include "core/ThemeManager.h"
#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>

namespace AetherSDR {
HostNoiseReductionWidget::HostNoiseReductionWidget(QWidget* parent)
    : QWidget(parent), m_receiver(new QComboBox(this)),
      m_enable(new QPushButton(tr("NNR"), this)),
      m_level(new QSlider(Qt::Horizontal, this)), m_value(new QLabel(this))
{
    setObjectName(QStringLiteral("hostNnrControls"));
    auto* layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 4);
    layout->setSpacing(4);
    m_enable->setObjectName(QStringLiteral("dspMethodBtnNNR"));
    m_enable->setAccessibleName(tr("Neural noise reduction"));
    m_enable->setCheckable(true);
    m_enable->setToolTip(tr("WDSP neural noise reduction for the selected receiver."));
    ThemeManager::instance().applyStyleSheet(m_enable,
        "QPushButton { color: {{color.text.primary}}; background: {{color.background.2}}; "
        "border: 1px solid {{color.border.subtle}}; padding: 3px; }"
        "QPushButton:checked { background: {{color.accent}}; }"
        "QPushButton:disabled { color: {{color.text.disabled}}; }");
    m_receiver->setObjectName(QStringLiteral("nnrReceiver"));
    m_receiver->setAccessibleName(tr("NNR receiver"));
    m_level->setObjectName(QStringLiteral("nnrLevel"));
    m_level->setAccessibleName(tr("NNR level"));
    m_level->setRange(0, 100);
    m_level->setToolTip(tr("Higher levels allow stronger noise reduction."));
    layout->addWidget(m_enable, 0, 0);
    layout->addWidget(m_receiver, 0, 1, 1, 2);
    layout->addWidget(new QLabel(tr("Level"), this), 1, 0);
    layout->addWidget(m_level, 1, 1);
    layout->addWidget(m_value, 1, 2);
    layout->setColumnStretch(1, 1);
    connect(m_receiver, &QComboBox::currentIndexChanged, this, [this] { sync(); });
    connect(m_enable, &QPushButton::clicked, this, [this](bool on) {
        if (SliceModel* slice = selectedSlice()) { slice->setNr(on); }
        sync();
    });
    connect(m_level, &QSlider::valueChanged, this, [this](int level) {
        if (SliceModel* slice = selectedSlice()) { slice->setNrLevel(level); }
        sync();
    });
    setSlices({}, false);
}

SliceModel* HostNoiseReductionWidget::selectedSlice() const
{
    if (m_receiver->currentIndex() < 0) { return nullptr; }
    const int id = m_receiver->currentData().toInt();
    for (const auto& slice : m_slices) {
        if (slice && slice->sliceId() == id) { return slice.data(); }
    }
    return nullptr;
}

void HostNoiseReductionWidget::setSlices(const QList<SliceModel*>& slices, bool available)
{
    const int previous = selectedSlice() ? selectedSlice()->sliceId() : -1;
    for (const auto& connection : m_connections) { disconnect(connection); }
    m_connections.clear();
    m_slices.clear();
    const QSignalBlocker block(m_receiver);
    m_receiver->clear();
    for (SliceModel* slice : slices) {
        if (!slice) { continue; }
        m_slices.append(slice);
        m_receiver->addItem(tr("Slice %1").arg(slice->letter()), slice->sliceId());
        m_connections.append(connect(slice, &SliceModel::nrChanged, this, [this] { sync(); }));
        m_connections.append(connect(slice, &SliceModel::nrLevelChanged, this, [this] { sync(); }));
        m_connections.append(connect(slice, &SliceModel::modeChanged, this, [this] { sync(); }));
        m_connections.append(connect(slice, &QObject::destroyed, this, [this] { sync(); }));
    }
    const int index = m_receiver->findData(previous);
    if (index >= 0) { m_receiver->setCurrentIndex(index); }
    setVisible(available);
    setEnabled(available && !slices.isEmpty());
    sync();
}

void HostNoiseReductionWidget::selectSlice(int id)
{
    const int index = m_receiver->findData(id);
    if (index >= 0) { m_receiver->setCurrentIndex(index); }
}

void HostNoiseReductionWidget::sync()
{
    const SliceModel* slice = selectedSlice();
    const bool supported = slice && slice->mode() != QLatin1String("FM")
        && slice->mode() != QLatin1String("NFM") && slice->mode() != QLatin1String("DFM");
    const QSignalBlocker enableBlock(m_enable);
    const QSignalBlocker levelBlock(m_level);
    m_enable->setEnabled(supported);
    m_level->setEnabled(supported);
    m_enable->setChecked(slice && slice->nrOn());
    m_level->setValue(slice ? slice->nrLevel() : 50);
    m_value->setText(QString::number(m_level->value()));
}
} // namespace AetherSDR
