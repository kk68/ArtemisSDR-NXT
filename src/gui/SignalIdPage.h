// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Signal ID tab of the modem window: listens on slice A (SunSDR), shows the
// channel level against its noise floor, and for each transmission what it
// most likely is, with the evidence and any decoded packets, plus a log.

#include "models/SignalIdSession.h"

#include <QList>
#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;
class QTableWidget;

namespace AetherSDR {

class RadioModel;

class SignalIdPage : public QWidget {
    Q_OBJECT

public:
    explicit SignalIdPage(RadioModel* radio, QWidget* parent = nullptr);

signals:
    // The user asked for the tab that receives this kind (DMR, Fusion, D-STAR, APRS).
    void openModeTab(AetherSDR::sigid::Kind kind);

private:
    void startStop();
    void refreshStatus();
    void refreshLevel();
    void onResult(const SignalIdResult& r);

    RadioModel* m_radio;
    QLabel* m_dot{nullptr};
    QLabel* m_state{nullptr};
    QLabel* m_channel{nullptr};
    QPushButton* m_startStop{nullptr};
    QLabel* m_error{nullptr};
    QProgressBar* m_level{nullptr};
    QLabel* m_levelText{nullptr};
    QLabel* m_verdict{nullptr};
    QLabel* m_confidence{nullptr};
    QLabel* m_evidence{nullptr};
    QPushButton* m_openTab{nullptr};
    QTableWidget* m_log{nullptr};
    qint64 m_liveId{-1};
    int m_liveConfidence{0};
    QList<qint64> m_doneIds;   // recent finished transmissions
    int m_liveRow{-1};
    sigid::Kind m_lastKind{sigid::Kind::Unknown};
};

} // namespace AetherSDR
