#pragma once

#include "core/TxPowerCalibration.h"
#include "core/Lp500Protocol.h"

#include <QPointer>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace AetherSDR {
class Lp500Connection;
class RadioModel;
class SliceModel;

class PowerCalibrationWidget final : public QWidget {
    Q_OBJECT

public:
    PowerCalibrationWidget(RadioModel* radio, Lp500Connection* meter,
                           QWidget* parent = nullptr);
    ~PowerCalibrationWidget() override;

private slots:
    void startCalibration();
    void cancelCalibration();
    void advance();
    void onTelemetry(const Lp500::Telemetry& telemetry);
    void acceptManualReading();
    void exportCalibration();
    void importCalibration();
    void resetCalibration();

private:
    enum class Phase { Idle, WaitingForFrequency, Settling, Sampling,
                       ManualEntry, Cooling };

    void beginPoint();
    void finish(bool success, const QString& message);
    void updateMeterStatus();
    void updateMappingStatus();
    void rebuildResultsTable(const QString& excludeBand = {});
    void appendResult(const QString& band, int drivePercent, double measuredWatts,
                      double measuredSwr);
    [[nodiscard]] SliceModel* calibrationSlice() const;
    [[nodiscard]] QString selectedBand() const;

    RadioModel* m_radio{nullptr};
    Lp500Connection* m_meter{nullptr};
    QComboBox* m_band{nullptr};
    QComboBox* m_method{nullptr};
    QDoubleSpinBox* m_frequency{nullptr};
    QSpinBox* m_maxDrive{nullptr};
    QDoubleSpinBox* m_maxWatts{nullptr};
    QDoubleSpinBox* m_maxSwr{nullptr};
    QCheckBox* m_safeLoad{nullptr};
    QLabel* m_meterStatus{nullptr};
    QLabel* m_runStatus{nullptr};
    QLabel* m_mappingStatus{nullptr};
    QProgressBar* m_progress{nullptr};
    QTableWidget* m_results{nullptr};
    QPushButton* m_start{nullptr};
    QPushButton* m_cancel{nullptr};
    QPushButton* m_acceptManual{nullptr};
    QDoubleSpinBox* m_manualWatts{nullptr};
    QDoubleSpinBox* m_manualSwr{nullptr};
    QTimer m_timer;
    Phase m_phase{Phase::Idle};
    QVector<double> m_targetsWatts;
    QVector<TxPowerCalibrationPoint> m_points;
    TxPowerSampleWindow m_samples;
    TxPowerSampleWindow m_swrSamples;
    TxPowerSampleWindow m_radioMeterSamples;
    TxPowerSampleWindow m_forwardAdcSamples;
    TxPowerSampleWindow m_reverseAdcSamples;
    int m_stepIndex{0};
    int m_currentDrive{0};
    int m_attempt{0};
    int m_lowerDrive{0};
    int m_upperDrive{101};
    bool m_retryCurrentTarget{false};
    bool m_manualMode{false};
    int m_phaseTicks{0};
    int m_originalTunePower{0};
    double m_originalFrequencyMhz{0.0};
    double m_lastSwr{1.0};
};

} // namespace AetherSDR
