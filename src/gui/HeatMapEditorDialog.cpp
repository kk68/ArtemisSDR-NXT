#include "HeatMapEditorDialog.h"
#include "core/AppSettings.h"

#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QTableWidget>
#include <QVBoxLayout>

namespace AetherSDR {
namespace {
void setSwatch(QPushButton* button, const QColor& color)
{
    button->setProperty("heatColor", color);
    button->setText(color.name(QColor::HexRgb).toUpper());
    QPixmap pixmap(32, 16);
    pixmap.fill(color);
    button->setIcon(QIcon(pixmap));
}
}

HeatMapEditorDialog::HeatMapEditorDialog(QWidget* parent)
    : PersistentDialog(tr("Panadapter Heat Map — Floor ± dB"),
                       QStringLiteral("HeatMapEditor/Geometry"), parent)
{
    setObjectName(QStringLiteral("heatMapEditor"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(540, 580);
    auto* layout = new QVBoxLayout(bodyWidget());
    auto* help = new QLabel(tr("Colours are set by distance above or below the floor. "
        "Auto follows the measured noise floor; Manual uses your floor setting. "
        "Absolute keeps the template fixed at its reference floor."), this);
    help->setWordWrap(true);
    layout->addWidget(help);
    auto* form = new QFormLayout;
    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("heatAnchorMode"));
    m_mode->addItem(tr("Auto — follow noise floor"), FftHeatMap::Anchor::Auto);
    m_mode->addItem(tr("Manual — set floor"), FftHeatMap::Anchor::Manual);
    m_mode->addItem(tr("Absolute — fixed template"), FftHeatMap::Anchor::Absolute);
    form->addRow(tr("Mode"), m_mode);
    m_manual = new QDoubleSpinBox(this);
    m_manual->setObjectName(QStringLiteral("heatManualFloor"));
    m_manual->setRange(-250.0, 50.0);
    m_manual->setDecimals(1);
    auto* floorRow = new QHBoxLayout;
    auto* slider = new QSlider(Qt::Horizontal, this);
    slider->setRange(-2500, 500);
    slider->setAccessibleName(tr("Manual heat-map floor"));
    floorRow->addWidget(slider, 1);
    floorRow->addWidget(m_manual);
    form->addRow(tr("Manual floor"), floorRow);
    connect(slider, &QSlider::valueChanged, this, [this](int value) {
        m_manual->setValue(value / 10.0);
    });
    connect(m_manual, &QDoubleSpinBox::valueChanged, this, [slider](double value) {
        slider->setValue(qRound(value * 10.0));
    });
    m_reference = new QDoubleSpinBox(this);
    m_reference->setObjectName(QStringLiteral("heatReferenceFloor"));
    m_reference->setRange(-250.0, 50.0);
    m_reference->setDecimals(1);
    m_reference->setReadOnly(true);
    m_reference->setButtonSymbols(QAbstractSpinBox::NoButtons);
    form->addRow(tr("Template reference"), m_reference);
    layout->addLayout(form);
    m_liveLabel = new QLabel(this);
    layout->addWidget(m_liveLabel);
    m_capture = new QPushButton(tr("Use current floor as template reference"), this);
    m_capture->setObjectName(QStringLiteral("heatCaptureFloor"));
    m_capture->setToolTip(tr("Keep the template's existing signal levels and express them relative to the current floor."));
    layout->addWidget(m_capture);
    m_table = new QTableWidget(0, 2, this);
    m_table->setObjectName(QStringLiteral("heatStops"));
    m_table->setHorizontalHeaderLabels({tr("Floor offset (± dB)"), tr("Colour")});
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_table, 1);
    auto* rowButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add stop"), this);
    auto* remove = new QPushButton(tr("Remove selected"), this);
    auto* defaults = new QPushButton(tr("Artemis defaults"), this);
    rowButtons->addWidget(add);
    rowButtons->addWidget(remove);
    rowButtons->addWidget(defaults);
    layout->addLayout(rowButtons);
    connect(add, &QPushButton::clicked, this, [this] { addRow({0.0f, QColor(Qt::white)}); });
    connect(remove, &QPushButton::clicked, this, [this] {
        if (m_table->rowCount() > 2 && m_table->currentRow() >= 0) {
            m_table->removeRow(m_table->currentRow());
        }
    });
    connect(defaults, &QPushButton::clicked, this, [this] {
        m_reference->setValue(-135.0);
        m_table->setRowCount(0);
        for (FftHeatMap::Stop stop : FftHeatMap::defaultStops()) {
            stop.dbm += 135.0f;
            addRow(stop);
        }
    });
    connect(m_capture, &QPushButton::clicked, this, [this] {
        if (!FftHeatMap::Anchor::validFloor(m_liveFloor)) { return; }
        QVector<FftHeatMap::Stop> stops = offsets();
        const double newReference = std::round(m_liveFloor * 10.0) / 10.0;
        // Capture the currently effective palette, including an existing
        // Auto/Manual shift. Recapturing in Auto must not move the colours.
        const double effectiveFloor = m_reference->value() + anchor().offset(m_liveFloor);
        const float delta = static_cast<float>(effectiveFloor - newReference);
        m_reference->setValue(newReference);
        m_manual->setValue(newReference);
        m_table->setRowCount(0);
        for (FftHeatMap::Stop stop : stops) {
            stop.dbm += delta;
            addRow(stop);
        }
    });
    auto* favouriteRow = new QHBoxLayout;
    auto* save = new QPushButton(tr("Save favourite"), this);
    auto* load = new QPushButton(tr("Load favourite"), this);
    save->setObjectName(QStringLiteral("heatSaveFavourite"));
    load->setObjectName(QStringLiteral("heatLoadFavourite"));
    save->setToolTip(tr("Save these floor offsets and colours for use on any radio or band."));
    favouriteRow->addWidget(save);
    favouriteRow->addWidget(load);
    layout->addLayout(favouriteRow);
    connect(save, &QPushButton::clicked, this, [this, load] {
        const QJsonObject favourite{{"version", 1},
            {"offsets", FftHeatMap::serializeStops(offsets())}};
        auto& settings = AppSettings::instance();
        settings.setValue("HeatMapEditor/Favourite", QString::fromUtf8(
            QJsonDocument(favourite).toJson(QJsonDocument::Compact)));
        settings.save();
        load->setEnabled(true);
    });
    load->setEnabled(!AppSettings::instance().value("HeatMapEditor/Favourite").toString().isEmpty());
    connect(load, &QPushButton::clicked, this, [this] {
        const QJsonObject favourite = QJsonDocument::fromJson(AppSettings::instance()
            .value("HeatMapEditor/Favourite").toString().toUtf8()).object();
        if (favourite.value("version").toInt() != 1 || !favourite.value("offsets").isString()) { return; }
        m_table->setRowCount(0);
        for (const FftHeatMap::Stop& stop : FftHeatMap::parseStops(favourite.value("offsets").toString())) {
            addRow(stop);
        }
        m_mode->setCurrentIndex(m_mode->findData(FftHeatMap::Anchor::Auto));
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
    buttons->button(QDialogButtonBox::Apply)->setObjectName(QStringLiteral("heatApply"));
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] {
        QVector<FftHeatMap::Stop> stops = offsets();
        for (FftHeatMap::Stop& stop : stops) { stop.dbm += static_cast<float>(m_reference->value()); }
        emit settingsApplied(FftHeatMap::serializeStops(stops), anchor().toJson());
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    layout->addWidget(buttons);
    connect(m_mode, &QComboBox::currentIndexChanged, this, [this, slider] {
        const bool manual = m_mode->currentData().toInt() == FftHeatMap::Anchor::Manual;
        m_manual->setEnabled(manual);
        slider->setEnabled(manual);
        refreshFloorLabel();
    });
    connect(m_manual, &QDoubleSpinBox::valueChanged, this, [this] { refreshFloorLabel(); });
    setSettings(QString::fromLatin1(FftHeatMap::kDefaultSpec), {}, QStringLiteral("dBm"));
}

void HeatMapEditorDialog::addRow(const FftHeatMap::Stop& offset)
{
    if (m_table->rowCount() >= FftHeatMap::kMaxGpuStops) { return; }
    const int row = m_table->rowCount();
    m_table->insertRow(row);
    auto* level = new QDoubleSpinBox(m_table);
    level->setRange(-300.0, 300.0);
    level->setDecimals(1);
    level->setSuffix(tr(" dB"));
    level->setValue(offset.dbm);
    level->setPrefix(offset.dbm >= 0.0f ? QStringLiteral("+") : QString());
    connect(level, &QDoubleSpinBox::valueChanged, level, [level](double value) {
        level->setPrefix(value >= 0.0 ? QStringLiteral("+") : QString());
    });
    level->setAccessibleName(tr("Colour stop offset from floor"));
    m_table->setCellWidget(row, 0, level);
    auto* color = new QPushButton(m_table);
    setSwatch(color, offset.color);
    connect(color, &QPushButton::clicked, color, [color] {
        auto* picker = new QColorDialog(color->property("heatColor").value<QColor>(), color);
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setWindowTitle(QObject::tr("Heat-map colour"));
        QObject::connect(picker, &QColorDialog::colorSelected, color,
                         [color](const QColor& chosen) { setSwatch(color, chosen); });
        picker->show();
    });
    m_table->setCellWidget(row, 1, color);
}

QVector<FftHeatMap::Stop> HeatMapEditorDialog::offsets() const
{
    QVector<FftHeatMap::Stop> result;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const auto* level = qobject_cast<QDoubleSpinBox*>(m_table->cellWidget(row, 0));
        const auto* color = qobject_cast<QPushButton*>(m_table->cellWidget(row, 1));
        result.push_back({static_cast<float>(level->value()), color->property("heatColor").value<QColor>()});
    }
    return result;
}

FftHeatMap::Anchor HeatMapEditorDialog::anchor() const
{
    return {static_cast<FftHeatMap::Anchor::Mode>(m_mode->currentData().toInt()),
            m_manual->value(), m_reference->value()};
}

void HeatMapEditorDialog::setSettings(const QString& stops, const QJsonObject& config, const QString& units)
{
    m_units = units;
    const FftHeatMap::Anchor state = FftHeatMap::Anchor::fromJson(config);
    m_reference->setValue(state.referenceFloor);
    m_manual->setValue(state.manualFloor);
    m_manual->setSuffix(QStringLiteral(" ") + units);
    m_reference->setSuffix(QStringLiteral(" ") + units);
    m_mode->setCurrentIndex(m_mode->findData(state.mode));
    m_table->setRowCount(0);
    for (FftHeatMap::Stop stop : FftHeatMap::parseStops(stops)) {
        stop.dbm -= static_cast<float>(state.referenceFloor);
        addRow(stop);
    }
    refreshFloorLabel();
}

void HeatMapEditorDialog::setLiveFloor(double floor)
{
    m_liveFloor = floor;
    refreshFloorLabel();
}

void HeatMapEditorDialog::refreshFloorLabel()
{
    const bool valid = FftHeatMap::Anchor::validFloor(m_liveFloor);
    m_capture->setEnabled(valid);
    const FftHeatMap::Anchor state = anchor();
    const double effective = state.referenceFloor + state.offset(m_liveFloor);
    m_liveLabel->setText(tr("Live floor: %1   •   Preview floor: %2 %3%4")
        .arg(valid ? QString::number(m_liveFloor, 'f', 1) + " " + m_units : tr("waiting for RX"))
        .arg(effective, 0, 'f', 1).arg(m_units)
        .arg(!valid && state.mode == FftHeatMap::Anchor::Auto ? tr(" (manual fallback)") : QString()));
}

} // namespace AetherSDR
