#pragma once
#include "gui/PersistentDialog.h"
#include <QElapsedTimer>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace AetherSDR {
class QsoTrialDialog : public PersistentDialog {
    Q_OBJECT
public:
    explicit QsoTrialDialog(QWidget* parent = nullptr);
    void setOwnCall(const QString& call);
    void setAvailable(bool available);
    void setBlocked(bool blocked);
    void receiveReady();
    void receiveText(const QString& text);
    void observeMeter(float dbm);
    void receiveActivity(bool speaking);
    void invalidate();
signals:
    void freshReceiveRequested();
    void approved(const QString& text);
    void stopRequested();
protected:
    void hideEvent(QHideEvent* event) override;
private:
    void listen(bool manual = true);
    void prepare();
    void refresh();
    QLineEdit* m_own;
    QLineEdit* m_other;
    QLineEdit* m_strength;
    QComboBox* m_readability;
    QComboBox* m_action;
    QPlainTextEdit* m_heard;
    QPlainTextEdit* m_reply;
    QCheckBox* m_confirm;
    QCheckBox* m_autoReply;
    QLabel* m_status;
    QLabel* m_evidence;
    QPushButton* m_approve;
    QPushButton* m_listen;
    QPushButton* m_prepare;
    bool m_available{false};
    bool m_blocked{false};
    bool m_listening{false};
    bool m_waiting{false};
    bool m_resume{false};
    bool m_draft{false};
    bool m_autoSpent{false};
    QString m_autoCandidate;
    QElapsedTimer m_quiet;
    QElapsedTimer m_activityAge;
    QElapsedTimer m_autoAge;
    float m_peak{-160.0f};
    QElapsedTimer m_meterAge;
};
}
