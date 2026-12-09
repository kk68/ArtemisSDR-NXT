#include "PowerCalibrationWidget.h"

#include "ComboStyle.h"
#include "core/AnanPaGainModel.h"
#include "core/Lp500Connection.h"
#include "core/ThemeManager.h"
#include "models/BandDefs.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {
namespace {
constexpr int kTickMs = 100;
constexpr int kFrequencyWaitTicks = 8;
// Discard key-down overshoot and let the radio/coupler reach steady state.
// Every report received during this interval is deliberately discarded.
constexpr int kSettleTicks = 30;
constexpr int kSampleTimeoutTicks = 40;
constexpr int kCoolingTicks = 8;
constexpr int kMinimumSamples = 8;
constexpr int kMaximumAttempts = 8;
// Any keyed reading above this fraction of the abort limit unkeys at once,
// before the settle and sampling windows: the 200+ W the ANAN produced on
// 20 m ran for the full three-second settle before the old check saw it.
constexpr double kHardCeilingFactor = 1.25;

double acceptablePowerError(double targetWatts)
{
    if (targetWatts <= 5.0) {
        return 0.5;
    }
    if (targetWatts <= 25.0) {
        return 1.5;
    }
    return targetWatts * 0.03;
}
}

PowerCalibrationWidget::PowerCalibrationWidget(
    RadioModel* radio, Lp500Connection* meter, QWidget* parent)
    : QWidget(parent), m_radio(radio), m_meter(meter)
{
    auto& theme = ThemeManager::instance();
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(8);

    auto* instructions = new QLabel(
        tr("1. Connect the radio and a wattmeter to a suitable dummy load.\n"
           "2. Select Automatic for an LP-500/700, or Manual for any external meter.\n"
           "3. Confirm the safe load and start. ArtemisSDR-NXT keys each drive step and waits three "
           "seconds. In Manual mode, enter the stable watts and SWR shown by your meter."));
    instructions->setWordWrap(true);
    theme.applyStyleSheet(instructions,
        "QLabel { color: {{color.text.primary}}; font-size: 12px; padding: 6px; }");
    layout->addWidget(instructions);

    auto* setup = new QGroupBox(tr("Power Calibration Setup"));
    theme.applyStyleSheet(setup,
        "QGroupBox { border: 1px solid {{color.border.strong}}; border-radius: 4px; "
        "margin-top: 8px; padding-top: 12px; color: {{color.text.secondary}}; font-weight: bold; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }");
    auto* grid = new QGridLayout(setup);
    int row = 0;
    grid->addWidget(new QLabel(tr("Method:")), row, 0);
    m_method = new QComboBox;
    m_method->addItem(tr("Automatic — LP-500/700"), false);
    m_method->addItem(tr("Manual — any external wattmeter"), true);
    applyComboStyle(m_method);
    grid->addWidget(m_method, row, 1, 1, 3);
    ++row;
    grid->addWidget(new QLabel(tr("Band:")), row, 0);
    m_band = new QComboBox;
    applyComboStyle(m_band);
    for (const BandDef& band : kBands) {
        m_band->addItem(QString::fromLatin1(band.name), band.defaultFreqMhz);
    }
    grid->addWidget(m_band, row, 1);
    grid->addWidget(new QLabel(tr("Frequency:")), row, 2);
    m_frequency = new QDoubleSpinBox;
    m_frequency->setRange(0.1, 1300.0);
    m_frequency->setDecimals(6);
    m_frequency->setSuffix(tr(" MHz"));
    grid->addWidget(m_frequency, row, 3);
    ++row;

    grid->addWidget(new QLabel(tr("Maximum drive:")), row, 0);
    m_maxDrive = new QSpinBox;
    m_maxDrive->setRange(2, 100);
    m_maxDrive->setValue(100);
    m_maxDrive->setSuffix(tr(" %"));
    grid->addWidget(m_maxDrive, row, 1);
    grid->addWidget(new QLabel(tr("Abort above:")), row, 2);
    m_maxWatts = new QDoubleSpinBox;
    m_maxWatts->setRange(1.0, 5000.0);
    m_maxWatts->setValue(100.0);
    m_maxWatts->setSuffix(tr(" W"));
    grid->addWidget(m_maxWatts, row, 3);
    ++row;

    grid->addWidget(new QLabel(tr("Maximum SWR:")), row, 0);
    m_maxSwr = new QDoubleSpinBox;
    m_maxSwr->setRange(1.1, 5.0);
    m_maxSwr->setValue(1.8);
    m_maxSwr->setSingleStep(0.1);
    grid->addWidget(m_maxSwr, row, 1);
    m_safeLoad = new QCheckBox(tr("I confirm a safe load is connected"));
    grid->addWidget(m_safeLoad, row, 2, 1, 2);
    ++row;

    m_meterStatus = new QLabel;
    m_meterStatus->setWordWrap(true);
    grid->addWidget(m_meterStatus, row, 0, 1, 4);
    layout->addWidget(setup);

    auto* manualGroup = new QGroupBox(tr("Manual Reading"));
    auto* manualLayout = new QHBoxLayout(manualGroup);
    m_manualWatts = new QDoubleSpinBox;
    m_manualWatts->setRange(0.0, 5000.0);
    m_manualWatts->setDecimals(1);
    m_manualWatts->setSuffix(tr(" W"));
    m_manualSwr = new QDoubleSpinBox;
    m_manualSwr->setRange(1.0, 99.9);
    m_manualSwr->setDecimals(2);
    m_manualSwr->setValue(1.0);
    m_acceptManual = new QPushButton(tr("Accept Reading and Continue"));
    m_acceptManual->setEnabled(false);
    manualLayout->addWidget(new QLabel(tr("Measured power:")));
    manualLayout->addWidget(m_manualWatts);
    manualLayout->addWidget(new QLabel(tr("SWR:")));
    manualLayout->addWidget(m_manualSwr);
    manualLayout->addWidget(m_acceptManual);
    manualGroup->setVisible(false);
    layout->addWidget(manualGroup);
    connect(m_method, &QComboBox::currentIndexChanged, this,
            [this, manualGroup](int) {
        manualGroup->setVisible(m_method->currentData().toBool());
        updateMeterStatus();
    });
    connect(m_acceptManual, &QPushButton::clicked, this,
            &PowerCalibrationWidget::acceptManualReading);

    m_mappingStatus = new QLabel;
    m_mappingStatus->setWordWrap(true);
    theme.applyStyleSheet(m_mappingStatus,
        "QLabel { color: {{color.accent}}; font-size: 12px; padding: 4px; }");
    layout->addWidget(m_mappingStatus);

    m_runStatus = new QLabel(tr("Ready"));
    m_runStatus->setWordWrap(true);
    theme.applyStyleSheet(m_runStatus,
        "QLabel { color: {{color.text.secondary}}; font-size: 12px; padding: 4px; }");
    layout->addWidget(m_runStatus);
    m_progress = new QProgressBar;
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    layout->addWidget(m_progress);

    m_results = new QTableWidget(0, 4);
    m_results->setHorizontalHeaderLabels(
        {tr("Band"), tr("Power level set (drive %)"), tr("Power measured (W)"),
         tr("SWR measured")});
    m_results->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_results->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_results->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_results->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_results->verticalHeader()->setVisible(false);
    m_results->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(m_results);

    auto* buttons = new QHBoxLayout;
    m_start = new QPushButton(tr("Start Calibration"));
    m_cancel = new QPushButton(tr("Cancel and Unkey"));
    m_cancel->setEnabled(false);
    auto* exportButton = new QPushButton(tr("Export All Curves…"));
    auto* importButton = new QPushButton(tr("Import Curves…"));
    auto* resetButton = new QPushButton(
        radio && radio->family() == QLatin1String("sunsdr2dx")
            ? tr("Reset to SunSDR Standard") : tr("Remove Custom Curves"));
    buttons->addWidget(m_start);
    buttons->addWidget(m_cancel);
    buttons->addWidget(exportButton);
    buttons->addWidget(importButton);
    buttons->addWidget(resetButton);
    buttons->addStretch();
    layout->addLayout(buttons);

    connect(m_band, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_frequency->setValue(m_band->itemData(index).toDouble());
        updateMappingStatus();
    });
    m_frequency->setValue(m_band->currentData().toDouble());
    connect(m_start, &QPushButton::clicked, this,
            &PowerCalibrationWidget::startCalibration);
    connect(m_cancel, &QPushButton::clicked, this,
            &PowerCalibrationWidget::cancelCalibration);
    connect(exportButton, &QPushButton::clicked, this,
            &PowerCalibrationWidget::exportCalibration);
    connect(importButton, &QPushButton::clicked, this,
            &PowerCalibrationWidget::importCalibration);
    connect(resetButton, &QPushButton::clicked, this,
            &PowerCalibrationWidget::resetCalibration);
    connect(&m_timer, &QTimer::timeout, this, &PowerCalibrationWidget::advance);
    m_timer.setInterval(kTickMs);
    m_timer.setTimerType(Qt::PreciseTimer);
    if (m_meter) {
        connect(m_meter, &Lp500Connection::telemetryUpdated, this,
                &PowerCalibrationWidget::onTelemetry);
        connect(m_meter, &Lp500Connection::disconnected, this, [this] {
            updateMeterStatus();
            if (!m_manualMode && m_phase != Phase::Idle) {
                finish(false, tr("LP-500 disconnected; TUNE stopped."));
            }
        });
        connect(m_meter, &Lp500Connection::respondingChanged, this, [this](bool responding) {
            updateMeterStatus();
            if (!m_manualMode && !responding && m_phase != Phase::Idle) {
                finish(false, tr("LP-500 telemetry became stale; TUNE stopped."));
            }
        });
    }
    connect(&m_radio->transmitModel(), &TransmitModel::tunePowerChanged,
            this, [this](int) { updateMappingStatus(); });
    updateMeterStatus();
    rebuildResultsTable();
    updateMappingStatus();
}

PowerCalibrationWidget::~PowerCalibrationWidget()
{
    if (m_phase != Phase::Idle) {
        finish(false, QString{});
    }
}

SliceModel* PowerCalibrationWidget::calibrationSlice() const
{
    if (!m_radio) {
        return nullptr;
    }
    const QList<SliceModel*> slices = m_radio->slices();
    for (SliceModel* slice : slices) {
        if (slice && slice->isTxSlice()) {
            return slice;
        }
    }
    return slices.isEmpty() ? nullptr : slices.front();
}

QString PowerCalibrationWidget::selectedBand() const
{
    return m_band->currentText();
}

void PowerCalibrationWidget::startCalibration()
{
    m_manualMode = m_method->currentData().toBool();
    if (!m_radio || !m_radio->isConnected()
        || (!m_manualMode && (!m_meter || !m_meter->isResponding()))) {
        QMessageBox::warning(this, tr("Power Calibration"),
                             m_manualMode
                                 ? tr("Connect the radio first.")
                                 : tr("Connect the radio and enable a responding LP-500 first."));
        return;
    }
    TransmitModel& tx = m_radio->transmitModel();
    if (tx.isTransmitting() || tx.isMox() || tx.isTuning()) {
        QMessageBox::warning(this, tr("Power Calibration"),
                             tr("The transmitter is already active. Unkey it before calibration."));
        return;
    }
    SliceModel* slice = calibrationSlice();
    if (!slice || !m_safeLoad->isChecked()) {
        QMessageBox::warning(this, tr("Power Calibration"),
                             tr("Select a TX slice and confirm that a safe load is connected."));
        return;
    }
    const int bandIndex = m_band->currentIndex();
    if (bandIndex < 0 || bandIndex >= kBandCount
        || m_frequency->value() < kBands[bandIndex].lowMhz
        || m_frequency->value() > kBands[bandIndex].highMhz) {
        QMessageBox::warning(this, tr("Power Calibration"),
                             tr("The calibration frequency must be inside the selected band."));
        return;
    }
    if (QMessageBox::question(
            this, m_manualMode ? tr("Manual TUNE Calibration")
                               : tr("Automatic TUNE Calibration"),
            tr("ArtemisSDR-NXT will transmit short carriers up to %1% drive. Confirm every "
               "reading stays below %2 W and SWR %3. Continue?")
                .arg(m_maxDrive->value()).arg(m_maxWatts->value(), 0, 'f', 1)
                .arg(m_maxSwr->value(), 0, 'f', 2)) != QMessageBox::Yes) {
        return;
    }

    static constexpr double candidates[] = {1.0, 2.0, 5.0, 10.0, 20.0,
                                             25.0, 50.0, 75.0, 100.0};
    // Thetis calibrates 12 m, 10 m and 6 m to 75 W on the 7000DLE family:
    // the PA does not make a clean 100 W there (live 2026-09-15: 12 m
    // could not converge on 100 W). Same ceiling for the sweep's ladder.
    const double bandCeiling = m_radio && m_radio->family() == QLatin1String("anan")
        ? ananBandMaxCalibrationWatts(selectedBand()) : 1.0e9;
    m_targetsWatts.clear();
    for (double watts : candidates) {
        if (m_manualMode ? watts <= m_maxDrive->value()
                         : (watts <= m_maxWatts->value() && watts <= bandCeiling)) {
            m_targetsWatts.push_back(watts);
        }
    }
    if (m_targetsWatts.size() < 2) {
        QMessageBox::warning(this, tr("Power Calibration"),
                             tr("The power limit must include at least the 1 W and 2 W targets."));
        return;
    }
    m_points.clear();
    rebuildResultsTable(selectedBand());
    m_stepIndex = 0;
    m_attempt = 0;
    m_retryCurrentTarget = false;
    m_originalTunePower = tx.tunePower();
    m_originalFrequencyMhz = slice->frequency();
    m_radio->setPowerCalibrationRawDriveMode(true);
    slice->setFrequency(m_frequency->value());
    m_phase = Phase::WaitingForFrequency;
    m_phaseTicks = 0;
    m_progress->setRange(0, m_targetsWatts.size());
    m_progress->setValue(0);
    m_start->setEnabled(false);
    m_cancel->setEnabled(true);
    m_method->setEnabled(false);
    m_runStatus->setText(tr("Moving to %1 MHz before the first carrier…")
                             .arg(m_frequency->value(), 0, 'f', 6));
    m_timer.start();
}

void PowerCalibrationWidget::beginPoint()
{
    TransmitModel& tx = m_radio->transmitModel();
    const double targetWatts = m_targetsWatts.at(m_stepIndex);
    if (m_manualMode) {
        m_currentDrive = qBound(1, qRound(targetWatts), m_maxDrive->value());
        m_attempt = 1;
    } else if (!m_retryCurrentTarget) {
        m_lowerDrive = 0;
        m_upperDrive = m_maxDrive->value() + 1;
        const QMap<QString, TxPowerCalibrationCurve> saved =
            TxPowerCalibrationStore::load(m_radio->settingsScope());
        const auto curveIt = saved.constFind(selectedBand());
        const std::optional<double> estimate = curveIt != saved.cend()
            ? curveIt.value().driveForWatts(targetWatts) : std::nullopt;
        const std::optional<QString> donor = nearestCalibratedBand(saved, selectedBand());
        const std::optional<double> borrowed = donor
            ? saved.value(*donor).driveForWatts(targetWatts) : std::nullopt;
        if (estimate) {
            m_currentDrive = qBound(1, qRound(*estimate), m_maxDrive->value());
        } else if (!m_points.isEmpty() && m_points.back().measuredWatts > 0.0) {
            // Square law (or steeper, if this band's points say so): the
            // step can only undershoot, and the retry bisects upward.
            m_currentDrive = qBound(
                m_points.back().drivePercent + 1,
                qRound(predictDriveForWatts(m_points.back().drivePercent,
                                            m_points.back().measuredWatts,
                                            targetWatts,
                                            fittedDriveExponent(m_points))),
                m_maxDrive->value());
        } else if (const std::optional<int> model = m_radio->modelDriveForWatts(selectedBand(), targetWatts)) {
            // First carrier on an unmeasured ANAN band: the PA gain model
            // (Thetis' 7000DLE table plus this radio's measured offset).
            // 1 W lands near 3 % drive; the square-law steps take it from there.
            m_currentDrive = qBound(1, *model, m_maxDrive->value());
        } else if (borrowed) {
            // First carrier on an unmeasured band: the nearest calibrated
            // band's drive, derated.
            m_currentDrive = qBound(1, qRound(*borrowed * kUncalibratedBandDriveScale),
                                    m_maxDrive->value());
        } else {
            m_currentDrive = qBound(1,
                qRound(targetWatts / m_maxWatts->value() * m_maxDrive->value()),
                m_maxDrive->value());
        }
        m_attempt = 1;
    }
    m_retryCurrentTarget = false;
    tx.setTunePower(m_currentDrive);
    m_samples.clear();
    m_swrSamples.clear();
    m_radioMeterSamples.clear();
    m_forwardAdcSamples.clear();
    m_reverseAdcSamples.clear();
    m_phaseTicks = 0;
    m_phase = Phase::Settling;
    tx.startTune(TransmitModel::PttSource::Tune);
    m_runStatus->setText(tr("Target %1 W (%2 of %3), attempt %4: %5% drive — "
                            "settling for 3 seconds before measurements…")
                             .arg(targetWatts, 0, 'f', 1).arg(m_stepIndex + 1)
                             .arg(m_targetsWatts.size()).arg(m_attempt)
                             .arg(m_currentDrive));
}

void PowerCalibrationWidget::advance()
{
    if (!m_radio || !m_radio->isConnected()
        || (!m_manualMode && (!m_meter || !m_meter->isResponding()))) {
        finish(false, m_manualMode
            ? tr("Radio connection was lost; TUNE stopped.")
            : tr("Radio or LP-500 connection was lost; TUNE stopped."));
        return;
    }
    ++m_phaseTicks;
    switch (m_phase) {
    case Phase::WaitingForFrequency:
        if (m_phaseTicks >= kFrequencyWaitTicks) {
            beginPoint();
        }
        break;
    case Phase::Settling:
        if (!m_radio->transmitModel().isTuning()) {
            finish(false, tr("The radio did not enter TUNE; calibration stopped."));
        } else if (m_phaseTicks >= kSettleTicks) {
            m_samples.clear();
            m_swrSamples.clear();
            m_radioMeterSamples.clear();
            m_forwardAdcSamples.clear();
            m_reverseAdcSamples.clear();
            m_phaseTicks = 0;
            if (m_manualMode) {
                m_phase = Phase::ManualEntry;
                m_acceptManual->setEnabled(true);
                m_manualWatts->setFocus();
                m_runStatus->setText(
                    tr("At %1% drive. Enter the stable external-meter watts and SWR, "
                       "then accept the reading.").arg(m_currentDrive));
            } else {
                m_phase = Phase::Sampling;
                m_runStatus->setText(tr("Target %1 W: capturing repeatable settled LP-500 live peak…")
                                         .arg(m_targetsWatts.at(m_stepIndex), 0, 'f', 1));
            }
        }
        break;
    case Phase::ManualEntry:
        m_radioMeterSamples.add(m_radio->lastBackendForwardPowerWatts());
        m_forwardAdcSamples.add(m_radio->lastBackendForwardAdc());
        m_reverseAdcSamples.add(m_radio->lastBackendReverseAdc());
        break;
    case Phase::Sampling: {
        if (m_lastSwr > m_maxSwr->value()) {
            finish(false, tr("SWR %1 exceeded the %2 limit; TUNE stopped.")
                              .arg(m_lastSwr, 0, 'f', 2).arg(m_maxSwr->value(), 0, 'f', 2));
            break;
        }
        if (const std::optional<double> measured =
                m_samples.settledPeak(kMinimumSamples)) {
            if (*measured > m_maxWatts->value()) {
                finish(false, tr("Measured power %1 W exceeded the %2 W limit; TUNE stopped.")
                                  .arg(*measured, 0, 'f', 1)
                                  .arg(m_maxWatts->value(), 0, 'f', 1));
                break;
            }
            const double targetWatts = m_targetsWatts.at(m_stepIndex);
            const double measuredSwr = m_swrSamples.stableMedian(kMinimumSamples, 0.08)
                .value_or(m_lastSwr);
            const double radioMeterWatts =
                m_radioMeterSamples.stableMedian(kMinimumSamples, 0.20)
                    .value_or(-1.0);
            const double forwardAdc =
                m_forwardAdcSamples.stableMedian(kMinimumSamples, 0.20)
                    .value_or(-1.0);
            const double reverseAdc =
                m_reverseAdcSamples.stableMedian(kMinimumSamples, 0.50)
                    .value_or(-1.0);
            m_radio->transmitModel().stopTune();
            m_phase = Phase::Cooling;
            m_phaseTicks = 0;
            const double tolerance = acceptablePowerError(targetWatts);
            if (std::abs(*measured - targetWatts) <= tolerance) {
                m_points.push_back(
                    {m_currentDrive, *measured, measuredSwr, radioMeterWatts,
                     forwardAdc, reverseAdc});
                appendResult(selectedBand(), m_currentDrive, *measured, measuredSwr);
                m_progress->setValue(m_stepIndex + 1);
                m_retryCurrentTarget = false;
                m_runStatus->setText(
                    tr("Target %1 W accepted at %2% drive (%3 W measured); cooling unkeyed…")
                        .arg(targetWatts, 0, 'f', 1).arg(m_currentDrive)
                        .arg(*measured, 0, 'f', 1));
            } else {
                if (*measured < targetWatts) {
                    m_lowerDrive = std::max(m_lowerDrive, m_currentDrive);
                } else {
                    m_upperDrive = std::min(m_upperDrive, m_currentDrive);
                }
                // Drive is an integer register. If measurements now bracket
                // the target on adjacent drive values, no further retry can
                // improve it. Keep the already accepted monotonic points and
                // move to the next target instead of oscillating until the
                // attempt limit (for example, 12 m 1% versus 2%).
                if (m_lowerDrive > 0
                    && m_upperDrive <= m_maxDrive->value()
                    && m_upperDrive - m_lowerDrive <= 1) {
                    m_retryCurrentTarget = false;
                    m_progress->setValue(m_stepIndex + 1);
                    m_runStatus->setText(
                        tr("Target %1 W falls between adjacent %2% and %3% drive "
                           "steps; skipping that unattainable target and continuing…")
                            .arg(targetWatts, 0, 'f', 1)
                            .arg(m_lowerDrive).arg(m_upperDrive));
                    break;
                }
                if (m_attempt >= kMaximumAttempts
                    || (*measured < targetWatts
                        && m_currentDrive >= m_maxDrive->value())) {
                    const bool saturated = *measured < targetWatts
                        && m_currentDrive >= m_maxDrive->value();
                    if (saturated && (m_points.isEmpty()
                        || (m_currentDrive > m_points.back().drivePercent
                            && *measured > m_points.back().measuredWatts))) {
                        m_points.push_back(
                            {m_currentDrive, *measured, measuredSwr, radioMeterWatts,
                             forwardAdc, reverseAdc});
                        appendResult(selectedBand(), m_currentDrive, *measured, measuredSwr);
                    }
                    if (saturated && m_points.size() >= 2) {
                        TxPowerCalibrationCurve curve;
                        QString error;
                        if (curve.setPoints(m_points, &error)) {
                            QMap<QString, TxPowerCalibrationCurve> curves =
                                TxPowerCalibrationStore::load(m_radio->settingsScope());
                            curves.insert(selectedBand(), curve);
                            if (TxPowerCalibrationStore::save(
                                    m_radio->settingsScope(), curves)) {
                                finish(true,
                                    tr("%1 saturates at %2 W with %3% drive. The valid "
                                       "curve was saved; %4 W is unreachable.")
                                        .arg(selectedBand()).arg(*measured, 0, 'f', 1)
                                        .arg(m_currentDrive).arg(targetWatts, 0, 'f', 1));
                                break;
                            }
                        }
                    }
                    const bool atDriveLimit = *measured < targetWatts
                        && m_currentDrive >= m_maxDrive->value();
                    finish(false, atDriveLimit
                        ? tr("Could not reach %1 W at the %2% maximum drive. Previous "
                             "accepted points were not replaced.")
                              .arg(targetWatts, 0, 'f', 1).arg(m_maxDrive->value())
                        : tr("Could not converge on %1 W within %2 measured attempts. "
                             "Previous accepted points were not replaced.")
                              .arg(targetWatts, 0, 'f', 1).arg(m_attempt));
                    break;
                }
                int corrected = *measured > 0.0
                    ? qRound(predictDriveForWatts(m_currentDrive, *measured, targetWatts,
                                                  fittedDriveExponent(m_points)))
                    : m_currentDrive + 1;
                if (m_lowerDrive > 0 && m_upperDrive <= m_maxDrive->value()) {
                    corrected = (m_lowerDrive + m_upperDrive) / 2;
                }
                const int minimum = std::max(1, m_lowerDrive + 1);
                const int maximum = std::min(m_maxDrive->value(), m_upperDrive - 1);
                corrected = minimum <= maximum
                    ? qBound(minimum, corrected, maximum)
                    : qBound(1, corrected, m_maxDrive->value());
                if (*measured < targetWatts && corrected <= m_currentDrive) {
                    corrected = std::min(m_currentDrive + 1, m_maxDrive->value());
                } else if (*measured > targetWatts && corrected >= m_currentDrive) {
                    corrected = std::max(m_currentDrive - 1, 1);
                }
                m_currentDrive = corrected;
                ++m_attempt;
                m_retryCurrentTarget = true;
                m_runStatus->setText(
                    tr("Target %1 W measured %2 W; retrying at %3% drive after cooling…")
                        .arg(targetWatts, 0, 'f', 1).arg(*measured, 0, 'f', 1)
                        .arg(m_currentDrive));
            }
        } else if (m_phaseTicks >= kSampleTimeoutTicks) {
            finish(false, tr("LP-500 did not provide enough live-peak samples; TUNE stopped."));
        }
        break;
    }
    case Phase::Cooling:
        if (m_phaseTicks >= kCoolingTicks) {
            if (m_retryCurrentTarget) {
                beginPoint();
                break;
            }
            ++m_stepIndex;
            if (m_stepIndex >= m_targetsWatts.size()) {
                TxPowerCalibrationCurve curve;
                QString error;
                if (!curve.setPoints(m_points, &error)) {
                    finish(false, tr("Curve rejected: %1").arg(error));
                    break;
                }
                QMap<QString, TxPowerCalibrationCurve> curves =
                    TxPowerCalibrationStore::load(m_radio->settingsScope());
                curves.insert(selectedBand(), curve);
                if (!TxPowerCalibrationStore::save(m_radio->settingsScope(), curves)) {
                    finish(false, tr("Could not save the radio-scoped calibration."));
                    break;
                }
                finish(true, tr("%1 calibration saved with %2 measured points.")
                                 .arg(selectedBand()).arg(m_points.size()));
            } else {
                beginPoint();
            }
        }
        break;
    case Phase::Idle:
        break;
    }
}

void PowerCalibrationWidget::onTelemetry(const Lp500::Telemetry& telemetry)
{
    m_lastSwr = telemetry.swr;
    const bool keyed = m_phase == Phase::Settling || m_phase == Phase::Sampling
        || m_phase == Phase::ManualEntry;
    if (keyed && m_maxWatts && telemetry.peakWatts > m_maxWatts->value() * kHardCeilingFactor) {
        finish(false, tr("LP-500 read %1 W, above %2 W (%3% of the abort limit); TUNE stopped at once.")
                          .arg(telemetry.peakWatts, 0, 'f', 1)
                          .arg(m_maxWatts->value() * kHardCeilingFactor, 0, 'f', 1)
                          .arg(qRound(kHardCeilingFactor * 100.0)));
        return;
    }
    if (m_phase == Phase::Sampling) {
        // Use settled live peak, never the decaying peak-hold or the LP-500's
        // display-dependent averaged field. The preceding three-second delay
        // rejects key-down overshoot; the maximum of the following window is
        // the LP-500 live peak requested for this calibration method.
        m_samples.add(telemetry.peakWatts);
        m_swrSamples.add(telemetry.swr);
        if (m_radio) {
            m_radioMeterSamples.add(m_radio->lastBackendForwardPowerWatts());
            m_forwardAdcSamples.add(m_radio->lastBackendForwardAdc());
            m_reverseAdcSamples.add(m_radio->lastBackendReverseAdc());
        }
    }
    updateMeterStatus();
}

void PowerCalibrationWidget::cancelCalibration()
{
    finish(false, tr("Calibration cancelled; TUNE stopped and original settings restored."));
}

void PowerCalibrationWidget::acceptManualReading()
{
    if (!m_manualMode || m_phase != Phase::ManualEntry || !m_radio) {
        return;
    }
    const double watts = m_manualWatts->value();
    const double swr = m_manualSwr->value();
    if (watts <= 0.0 || watts > m_maxWatts->value()) {
        QMessageBox::warning(this, tr("Manual Calibration"),
                             tr("Enter power above 0 W and no higher than %1 W.")
                                 .arg(m_maxWatts->value(), 0, 'f', 1));
        return;
    }
    if (swr > m_maxSwr->value()) {
        QMessageBox::warning(this, tr("Manual Calibration"),
                             tr("Measured SWR %1 exceeds the %2 safety limit.")
                                 .arg(swr, 0, 'f', 2).arg(m_maxSwr->value(), 0, 'f', 2));
        return;
    }
    if (!m_points.isEmpty() && watts <= m_points.back().measuredWatts) {
        QMessageBox::warning(
            this, tr("Manual Calibration"),
            tr("Measured power must rise above the preceding %1 W point. Check the entry.")
                .arg(m_points.back().measuredWatts, 0, 'f', 1));
        return;
    }

    const double radioWatts = m_radioMeterSamples.stableMedian(3, 0.35)
        .value_or(m_radio->lastBackendForwardPowerWatts());
    const double forwardAdc = m_forwardAdcSamples.stableMedian(3, 0.35)
        .value_or(m_radio->lastBackendForwardAdc());
    const double reverseAdc = m_reverseAdcSamples.stableMedian(3, 0.75)
        .value_or(m_radio->lastBackendReverseAdc());
    m_points.push_back({m_currentDrive, watts, swr, radioWatts,
                        forwardAdc, reverseAdc});
    appendResult(selectedBand(), m_currentDrive, watts, swr);
    m_radio->transmitModel().stopTune();
    m_acceptManual->setEnabled(false);
    m_progress->setValue(m_stepIndex + 1);
    m_phase = Phase::Cooling;
    m_phaseTicks = 0;
    m_retryCurrentTarget = false;
    m_runStatus->setText(tr("Accepted %1 W at %2% drive; cooling unkeyed…")
                             .arg(watts, 0, 'f', 1).arg(m_currentDrive));
}

void PowerCalibrationWidget::finish(bool success, const QString& message)
{
    m_timer.stop();
    const bool runWasActive = m_phase != Phase::Idle;
    if (m_radio) {
        TransmitModel& tx = m_radio->transmitModel();
        tx.stopTune();
        m_radio->setPowerCalibrationRawDriveMode(false);
        tx.setTunePower(m_originalTunePower);
        if (SliceModel* slice = calibrationSlice();
            m_originalFrequencyMhz > 0.0 && slice) {
            slice->setFrequency(m_originalFrequencyMhz);
        }
    }
    // An aborted run (meter went quiet, ceiling tripped, cancel) still
    // measured real points; keep them as this band's curve up to the last
    // good target instead of discarding a run that was minutes from done
    // (live 2026-09-15: four 20 m points to 77 W lost when the LP-500 went
    // stale on the 100 W step). A rerun starts from this curve's estimates
    // and only has to add what is missing.
    QString finalMessage = message;
    if (!success && runWasActive && m_radio && m_points.size() >= 2) {
        TxPowerCalibrationCurve partial;
        QString error;
        if (partial.setPoints(m_points, &error)) {
            QMap<QString, TxPowerCalibrationCurve> curves =
                TxPowerCalibrationStore::load(m_radio->settingsScope());
            curves.insert(selectedBand(), partial);
            if (TxPowerCalibrationStore::save(m_radio->settingsScope(), curves)) {
                finalMessage += tr(" The %1 points measured so far were saved as the %2 curve "
                                   "(up to %3 W); run again to add the rest.")
                                    .arg(m_points.size()).arg(selectedBand())
                                    .arg(m_points.back().measuredWatts, 0, 'f', 1);
                rebuildResultsTable();
                updateMappingStatus();
            }
        }
    }
    m_phase = Phase::Idle;
    m_start->setEnabled(true);
    m_cancel->setEnabled(false);
    m_method->setEnabled(true);
    m_acceptManual->setEnabled(false);
    if (!finalMessage.isEmpty()) {
        m_runStatus->setText(finalMessage);
        ThemeManager::instance().applyStyleSheet(
            m_runStatus,
            success
                ? "QLabel { color: {{color.accent.success}}; font-size: 12px; padding: 4px; }"
                : "QLabel { color: {{color.accent.danger}}; font-size: 12px; padding: 4px; }");
    }
}

void PowerCalibrationWidget::updateMeterStatus()
{
    if (m_method && m_method->currentData().toBool()) {
        m_meterStatus->setText(
            tr("Manual mode: LP-500/700 is not required; enter readings from any wattmeter."));
        ThemeManager::instance().applyStyleSheet(
            m_meterStatus,
            QStringLiteral("QLabel { color: {{color.accent}}; font-size: 11px; }"));
        return;
    }
    QString text = tr("LP-500: disabled or disconnected");
    const char* token = "color.accent.danger";
    if (m_meter && m_meter->isConnected()) {
        text = m_meter->isResponding()
            ? tr("LP-500 ready: %1").arg(m_meter->description())
            : tr("LP-500 connected, waiting for telemetry");
        token = m_meter->isResponding() ? "color.accent.success" : "color.accent.warning";
    }
    m_meterStatus->setText(text);
    ThemeManager::instance().applyStyleSheet(
        m_meterStatus,
        QStringLiteral("QLabel { color: {{%1}}; font-size: 11px; }")
            .arg(QString::fromLatin1(token)));
}

void PowerCalibrationWidget::updateMappingStatus()
{
    if (!m_radio || !m_mappingStatus) {
        return;
    }
    const int requested = m_radio->transmitModel().tunePower();
    double estimated = requested;
    QString borrowed;
    const int drive = m_radio->calibratedPowerDrive(requested, &estimated, &borrowed);
    const bool hostCalibrated = m_radio->backendCapabilities().hasHostTxDriveCalibration;
    if (hostCalibrated && borrowed == QLatin1String("model")) {
        m_mappingStatus->setText(
            tr("Uncalibrated band: %1% requests %1 W → %2% internal drive from the ANAN "
               "PA gain model (Thetis' 7000DLE table shifted by this radio's measured "
               "bands), about %3 W. Calibrate this band for an exact mapping.")
                .arg(requested).arg(drive).arg(estimated, 0, 'f', 1));
    } else if (hostCalibrated && !borrowed.isEmpty()) {
        m_mappingStatus->setText(
            tr("Uncalibrated band: %1% requests %1 W → %2% internal drive, borrowed "
               "from the %3 curve and derated (roughly %4 W). Calibrate this band "
               "for an exact mapping.")
                .arg(requested).arg(drive).arg(borrowed).arg(estimated, 0, 'f', 1));
    } else if (hostCalibrated && drive != requested) {
        m_mappingStatus->setText(
            tr("Calibrated TUNE control: %1% requests %1 W → %2% internal drive "
               "→ approximately %3 W on the LP-500.")
                .arg(requested).arg(drive).arg(estimated, 0, 'f', 1));
    } else {
        m_mappingStatus->setText(
            tr("TUNE control: %1% requests approximately %1 W. "
               "No correction is needed or no saved curve matches the active TX band.")
                .arg(requested));
    }
}

void PowerCalibrationWidget::exportCalibration()
{
    if (!m_radio || m_phase != Phase::Idle) {
        return;
    }
    const QMap<QString, TxPowerCalibrationCurve> curves =
        TxPowerCalibrationStore::load(m_radio->settingsScope());
    if (curves.isEmpty()) {
        QMessageBox::information(this, tr("Export Calibration"),
                                 tr("There are no saved curves to export."));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export All Power Curves"),
        QStringLiteral("ArtemisSDR-NXT-power-calibration.json"),
        tr("ArtemisSDR-NXT calibration (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    const QByteArray data = QJsonDocument(
        TxPowerCalibrationStore::exportDocument(curves)).toJson(QJsonDocument::Indented);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()
        || !file.commit()) {
        QMessageBox::warning(this, tr("Export Calibration"),
                             tr("Could not write the calibration profile."));
        return;
    }
    m_runStatus->setText(
        tr("Exported %1 band curves. Import this file on another ArtemisSDR-NXT installation; "
           "no recalibration is required.").arg(curves.size()));
}

void PowerCalibrationWidget::importCalibration()
{
    if (!m_radio || m_phase != Phase::Idle) {
        return;
    }
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import Power Curves"), {}, tr("ArtemisSDR-NXT calibration (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    QFile file(path);
    QJsonParseError parseError;
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("Import Calibration"), tr("Could not read the file."));
        return;
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    QString error;
    std::optional<QMap<QString, TxPowerCalibrationCurve>> imported;
    if (parseError.error == QJsonParseError::NoError && document.isObject()) {
        imported = TxPowerCalibrationStore::importDocument(document.object(), &error);
    } else {
        error = parseError.errorString();
    }
    if (!imported) {
        QMessageBox::warning(this, tr("Import Calibration"),
                             tr("The profile is invalid: %1").arg(error));
        return;
    }

    QMap<QString, TxPowerCalibrationCurve> merged =
        TxPowerCalibrationStore::load(m_radio->settingsScope());
    QStringList replacements;
    for (auto it = imported->cbegin(); it != imported->cend(); ++it) {
        if (merged.contains(it.key())) {
            replacements.push_back(it.key());
        }
    }
    if (!replacements.isEmpty()
        && QMessageBox::question(
               this, tr("Import Calibration"),
               tr("Replace the existing curves for %1? All other saved bands will be preserved.")
                   .arg(replacements.join(QStringLiteral(", ")))) != QMessageBox::Yes) {
        return;
    }
    for (auto it = imported->cbegin(); it != imported->cend(); ++it) {
        merged.insert(it.key(), it.value());
    }
    if (!TxPowerCalibrationStore::save(m_radio->settingsScope(), merged)) {
        QMessageBox::warning(this, tr("Import Calibration"),
                             tr("The validated profile could not be saved."));
        return;
    }
    rebuildResultsTable();
    updateMappingStatus();
    m_runStatus->setText(
        tr("Imported %1 band curves; unrelated existing curves were preserved.")
            .arg(imported->size()));
}

void PowerCalibrationWidget::resetCalibration()
{
    if (!m_radio || m_phase != Phase::Idle) {
        return;
    }
    // The SunSDR2 DX ships a bundled standard curve; the ANAN falls back to
    // the PA gain model; any other host-calibrated radio to 1:1 drive. All
    // are per-radio removals: nothing here can reach another radio's curves.
    const bool bundledStandard = m_radio->family() == QLatin1String("sunsdr2dx");
    const bool ananModel = m_radio->family() == QLatin1String("anan");
    if (!m_radio->backendCapabilities().hasHostTxDriveCalibration) {
        QMessageBox::information(this, tr("Reset Calibration"),
                                 tr("This radio does not use host drive calibration."));
        return;
    }
    if (QMessageBox::question(
            this,
            bundledStandard ? tr("Reset to SunSDR Standard") : tr("Remove Custom Curves"),
            bundledStandard
                ? tr("Remove this radio's custom power curves and restore the bundled, "
                     "field-tested SunSDR standard curves?")
            : ananModel
                ? tr("Remove this radio's custom power curves? RF Power and Tune Pwr will "
                     "follow the ANAN PA gain model (Thetis' 7000DLE table) until you "
                     "calibrate again.")
                : tr("Remove this radio's custom power curves? RF Power and Tune Pwr will "
                     "map 1:1 onto drive until you calibrate again.")) != QMessageBox::Yes) {
        return;
    }
    if (!m_radio->settingsScope().removeFeature(QStringLiteral("txPowerCalibration"))) {
        QMessageBox::warning(this, tr("Reset Calibration"),
                             tr("Could not remove the custom calibration."));
        return;
    }
    rebuildResultsTable();
    updateMappingStatus();
    m_runStatus->setText(bundledStandard
        ? tr("Custom curves removed. The bundled SunSDR standard is now active.")
        : ananModel
        ? tr("Custom curves removed. The ANAN PA gain model is active until you calibrate again.")
        : tr("Custom curves removed. Drive maps 1:1 until you calibrate again."));
}

void PowerCalibrationWidget::appendResult(
    const QString& band, int drivePercent, double measuredWatts, double measuredSwr)
{
    const int row = m_results->rowCount();
    m_results->insertRow(row);
    m_results->setItem(row, 0, new QTableWidgetItem(band));
    m_results->setItem(row, 1,
                       new QTableWidgetItem(tr("%1 %").arg(drivePercent)));
    m_results->setItem(row, 2,
                       new QTableWidgetItem(tr("%1 W").arg(measuredWatts, 0, 'f', 1)));
    m_results->setItem(row, 3,
                       new QTableWidgetItem(QString::number(measuredSwr, 'f', 2)));
}

void PowerCalibrationWidget::rebuildResultsTable(const QString& excludeBand)
{
    m_results->setRowCount(0);
    if (!m_radio) {
        return;
    }
    const QMap<QString, TxPowerCalibrationCurve> curves =
        TxPowerCalibrationStore::load(m_radio->settingsScope());
    for (auto it = curves.cbegin(); it != curves.cend(); ++it) {
        if (it.key() == excludeBand) {
            continue;
        }
        for (const TxPowerCalibrationPoint& point : it.value().points()) {
            appendResult(it.key(), point.drivePercent, point.measuredWatts,
                         point.measuredSwr);
        }
    }
}

} // namespace AetherSDR
