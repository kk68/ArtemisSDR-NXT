// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// DMR tab of the modem window: start/stop in-app DMR receive (SunSDR), the
// channel state (lock, repeater, colour code), who is talking on each time
// slot right now, and a call log. Radio IDs are shown as callsigns when an
// ID list (RadioID.net user.csv or DMRIds.dat) has been loaded.

#include "models/DmrHostSession.h"

#include <QWidget>

class QLabel;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
class QTimer;

namespace AetherSDR {

class RadioModel;

class DmrModemPage : public QWidget {
    Q_OBJECT

public:
    explicit DmrModemPage(RadioModel* radio, QWidget* parent = nullptr);

private:
    void startStop();
    void loadIdList();
    void refreshStatus();
    void refreshLive();
    void onCall(const DmrCall& call);
    QString describeStation(quint32 id) const;
    QString describeTarget(const DmrCall& call) const;

    RadioModel* m_radio;
    QLabel* m_dot{nullptr};
    QLabel* m_state{nullptr};
    QLabel* m_channel{nullptr};
    QPushButton* m_startStop{nullptr};
    QLabel* m_slotTalker[2]{};
    QLabel* m_slotDetail[2]{};
    QTableWidget* m_log{nullptr};
    QTableWidgetItem* m_liveRow[2]{};
    QLabel* m_directory{nullptr};
    QLabel* m_error{nullptr};
    QTimer* m_tick{nullptr};
    bool m_hasCall[2]{};
    DmrCall m_live[2];

};

} // namespace AetherSDR
