// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Fusion tab of the modem window: start/stop in-app Yaesu System Fusion
// (C4FM) receive (SunSDR), the channel state, who is talking right now (with
// the repeaters it went through and the DG-ID), and a call log.

#include "models/YsfHostSession.h"

#include <QWidget>

class QLabel;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
class QTimer;

namespace AetherSDR {

class RadioModel;

class YsfModemPage : public QWidget {
    Q_OBJECT

public:
    explicit YsfModemPage(RadioModel* radio, QWidget* parent = nullptr);

private:
    void startStop();
    void refreshStatus();
    void refreshLive();
    void onCall(const YsfCall& call);

    RadioModel* m_radio;
    QLabel* m_dot{nullptr};
    QLabel* m_state{nullptr};
    QLabel* m_channel{nullptr};
    QPushButton* m_startStop{nullptr};
    QLabel* m_talker{nullptr};
    QLabel* m_detail{nullptr};
    QTableWidget* m_log{nullptr};
    QTableWidgetItem* m_liveRow{nullptr};
    QLabel* m_footer{nullptr};
    QLabel* m_error{nullptr};
    QTimer* m_tick{nullptr};
    bool m_hasCall{false};
    YsfCall m_live;
};

} // namespace AetherSDR
