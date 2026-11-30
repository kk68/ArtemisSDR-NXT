#pragma once

#include "PersistentDialog.h"
#include "FftHeatMap.h"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QTableWidget;
class QPushButton;

namespace AetherSDR {

class HeatMapEditorDialog : public PersistentDialog {
    Q_OBJECT
public:
    explicit HeatMapEditorDialog(QWidget* parent = nullptr);
    void setSettings(const QString& stops, const QJsonObject& anchor, const QString& units);
    void setLiveFloor(double floor);

signals:
    void settingsApplied(const QString& stops, const QJsonObject& anchor);

private:
    void addRow(const FftHeatMap::Stop& offset);
    QVector<FftHeatMap::Stop> offsets() const;
    FftHeatMap::Anchor anchor() const;
    void refreshFloorLabel();

    QComboBox* m_mode{};
    QDoubleSpinBox* m_manual{};
    QDoubleSpinBox* m_reference{};
    QTableWidget* m_table{};
    QLabel* m_liveLabel{};
    QPushButton* m_capture{};
    double m_liveFloor{-1000.0};
    QString m_units;
};

} // namespace AetherSDR
