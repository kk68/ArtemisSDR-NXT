#include "gui/QsoTrialDialog.h"
#include "models/QsoAssistDraft.h"
#include "core/TxKeyingMarker.h"
#include "core/ThemeManager.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QTimer>

namespace AetherSDR {
QsoTrialDialog::QsoTrialDialog(QWidget* parent)
    : PersistentDialog(tr("SSB QSO trial"), QStringLiteral("QsoTrialGeometry"), parent)
{
    setObjectName(QStringLiteral("QsoTrialDialog"));
    // Dark application styles suppress the native checkbox indicator. Use the
    // shared bordered indicator and checkmark, including live theme updates.
    ThemeManager::instance().applyStyleSheet(this,
        QStringLiteral("QCheckBox { color: {{color.text.primary}}; spacing: 8px; }")
        + ThemeManager::checkBoxIndicatorStyle());
    resize(630, 610);
    auto* root = new QVBoxLayout(bodyWidget());
    auto* info = new QLabel(tr("Single RX • Enable Copy Assist first. Review replies or explicitly arm automatic clarification."), this);
    info->setWordWrap(true);
    root->addWidget(info);
    auto* form = new QFormLayout;
    const auto field = [this](const char* name) {
        auto* edit = new QLineEdit(this);
        edit->setObjectName(QString::fromLatin1(name));
        edit->setMaxLength(30);
        return edit;
    };
    m_own = field("QsoOwnCall");
    m_other = field("QsoOtherCall");
    m_strength = field("QsoStrength");
    m_strength->setPlaceholderText(tr("Meter suggestion after reception, or enter manually"));
    m_readability = new QComboBox(this);
    m_readability->setObjectName(QStringLiteral("QsoReadability"));
    m_readability->addItems({tr("Choose readability"), tr("1 — unreadable"), tr("2 — barely readable"),
        tr("3 — considerable difficulty"), tr("4 — practically no difficulty"), tr("5 — perfectly readable")});
    m_action = new QComboBox(this);
    m_action->setObjectName(QStringLiteral("QsoAction"));
    m_action->addItems({tr("Check frequency"), tr("Call CQ"), tr("Answer CQ"), tr("Give report"),
        tr("Ask callsign again"), tr("Finish QSO")});
    form->addRow(tr("Your callsign:"), m_own);
    form->addRow(tr("Caller (verify):"), m_other);
    form->addRow(tr("Strength (verify):"), m_strength);
    form->addRow(tr("Readability:"), m_readability);
    form->addRow(tr("Next over:"), m_action);
    root->addLayout(form);
    m_heard = new QPlainTextEdit(this);
    m_heard->setReadOnly(true);
    m_heard->setMaximumHeight(100);
    m_heard->setPlaceholderText(tr("Completed Copy Assist transcript appears here"));
    root->addWidget(m_heard);
    m_evidence = new QLabel(this);
    m_evidence->setWordWrap(true);
    root->addWidget(m_evidence);
    auto* row = new QHBoxLayout;
    m_listen = new QPushButton(tr("Listen for next over"), this);
    m_listen->setObjectName(QStringLiteral("QsoListen"));
    m_prepare = new QPushButton(tr("Prepare reply"), this);
    m_prepare->setObjectName(QStringLiteral("QsoPrepare"));
    row->addWidget(m_listen);
    row->addWidget(m_prepare);
    root->addLayout(row);
    m_reply = new QPlainTextEdit(this);
    m_reply->setObjectName(QStringLiteral("QsoReply"));
    m_reply->setPlaceholderText(tr("Review and edit the proposed over"));
    root->addWidget(m_reply);
    m_confirm = new QCheckBox(tr("I verified the callsign, report, and that it is our turn to transmit"), this);
    m_confirm->setObjectName(QStringLiteral("QsoConfirm"));
    root->addWidget(m_confirm);
    m_autoReply = new QCheckBox(tr("Auto reply: one callsign-repeat request per listening cycle"), this);
    m_autoReply->setObjectName(QStringLiteral("QsoAutoReply"));
    markTxKeying(m_autoReply);
    markTxKeying(m_listen); // starts an armed auto-reply cycle
    m_autoReply->setToolTip(tr("May transmit without another click after unclear text and 1.5 seconds of detected quiet. Never sends reports automatically."));
    root->addWidget(m_autoReply);
    connect(m_autoReply, &QCheckBox::toggled, this, [this](bool on) {
        m_autoCandidate.clear();
        m_autoSpent = !on;
    });
    auto* autoTimer = new QTimer(this);
    autoTimer->setInterval(100);
    connect(autoTimer, &QTimer::timeout, this, [this] {
        if (m_autoCandidate.isEmpty()) { return; }
        if (!m_autoReply->isChecked() || m_autoSpent || !isVisible() || !m_available
            || m_blocked || m_autoAge.elapsed() > 10000) {
            m_autoCandidate.clear();
            return;
        }
        if (!m_quiet.isValid() || m_quiet.elapsed() < 1500
            || !m_activityAge.isValid() || m_activityAge.elapsed() > 300) { return; }
        const QString reply = m_autoCandidate;
        m_autoCandidate.clear();
        m_autoSpent = true;
        m_draft = false;
        m_resume = true;
        refresh();
        emit approved(reply); // explicit, nonpersistent checkbox arms this one bounded request
    });
    autoTimer->start();
    auto* transport = new QHBoxLayout;
    m_approve = new QPushButton(tr("Approve and transmit once"), this);
    m_approve->setObjectName(QStringLiteral("QsoApprove"));
    markTxKeying(m_approve);
    m_approve->setAutoDefault(false);
    auto* stop = new QPushButton(tr("Stop"), this);
    stop->setAutoDefault(false);
    transport->addWidget(m_approve);
    transport->addWidget(stop);
    root->addLayout(transport);
    m_status = new QLabel(tr("Stopped"), this);
    m_status->setWordWrap(true);
    root->addWidget(m_status);
    connect(m_listen, &QPushButton::clicked, this, [this] { listen(); });
    connect(m_prepare, &QPushButton::clicked, this, &QsoTrialDialog::prepare);
    connect(stop, &QPushButton::clicked, this, [this] { invalidate(); emit stopRequested(); });
    connect(m_confirm, &QCheckBox::toggled, this, &QsoTrialDialog::refresh);
    connect(m_reply, &QPlainTextEdit::textChanged, this, [this] { m_autoCandidate.clear(); m_confirm->setChecked(false); refresh(); });
    const auto changed = [this] { m_autoCandidate.clear(); m_draft = false; m_confirm->setChecked(false); refresh(); };
    for (QLineEdit* edit : {m_own, m_other, m_strength}) {
        connect(edit, &QLineEdit::textChanged, this, changed);
    }
    connect(m_action, &QComboBox::currentIndexChanged, this, changed);
    connect(m_readability, &QComboBox::currentIndexChanged, this, changed);
    connect(m_approve, &QPushButton::clicked, this, [this] {
        if (!m_approve->isEnabled()) { return; }
        const QString text = m_reply->toPlainText().trimmed();
        m_autoCandidate.clear();
        m_draft = false;
        m_listening = false;
        m_waiting = false;
        m_resume = true;
        m_confirm->setChecked(false);
        refresh(); // consume approval before calling the speech controller
        emit approved(text);
    });
    refresh();
}
void QsoTrialDialog::setOwnCall(const QString& call) { m_own->setText(call); }
void QsoTrialDialog::setAvailable(bool available)
{
    if (m_available == available) { return; }
    m_available = available;
    if (!available) { invalidate(); }
    refresh();
}
void QsoTrialDialog::setBlocked(bool blocked)
{
    if (m_blocked == blocked) { return; }
    m_blocked = blocked;
    m_autoCandidate.clear();
    m_quiet.invalidate();
    m_listening = false;
    m_waiting = false;
    m_draft = false;
    m_confirm->setChecked(false);
    if (!blocked && m_resume && isVisible() && m_available) {
        m_resume = false;
        listen(false);
    }
    refresh();
}
void QsoTrialDialog::listen(bool manual)
{
    if (!m_available || m_blocked) { return; }
    m_autoCandidate.clear();
    m_quiet.invalidate();
    if (manual) { m_autoSpent = false; }
    m_draft = false;
    m_listening = false;
    m_waiting = true;
    m_other->clear();
    m_strength->clear();
    m_readability->setCurrentIndex(0);
    m_heard->clear();
    m_evidence->clear();
    m_reply->clear();
    m_peak = -160.0f;
    m_meterAge.invalidate();
    m_status->setText(tr("Clearing old audio…"));
    refresh();
    emit freshReceiveRequested();
}
void QsoTrialDialog::receiveReady()
{
    if (m_waiting && m_available && !m_blocked && isVisible()) {
        m_waiting = false;
        m_listening = true;
        m_status->setText(tr("Listening — waiting for a completed over"));
    }
}
void QsoTrialDialog::receiveActivity(bool speaking)
{
    m_activityAge.restart();
    if (speaking) { m_quiet.invalidate(); }
    else if (!m_quiet.isValid()) { m_quiet.start(); }
}
void QsoTrialDialog::observeMeter(float dbm)
{
    if (m_listening && !qsoStrength(dbm).isEmpty()) {
        m_peak = qMax(m_peak, dbm);
        m_meterAge.restart();
    }
}
void QsoTrialDialog::receiveText(const QString& text)
{
    if (!m_autoCandidate.isEmpty()) {
        m_autoCandidate.clear();
        m_listening = true; // a newer decode supersedes an unsent clarification
    }
    if (!m_listening || m_blocked || !m_available || text.trimmed().isEmpty()) { return; }
    m_listening = false; // freeze one result; later callers cannot replace the review
    m_heard->setPlainText(text.left(4000));
    const QStringList calls = qsoCallsignCandidates(text, m_own->text().trimmed());
    m_other->setText(calls.size() == 1 ? calls.first() : QString());
    if (m_meterAge.isValid() && m_meterAge.elapsed() < 2000) {
        m_strength->setText(qsoStrength(m_peak));
    }
    m_evidence->setText(tr("Candidates: %1. Meter peak: %2. Verify that the reading belongs to the caller; readability is your assessment.")
        .arg(calls.isEmpty() ? tr("none — ask again") : calls.join(QStringLiteral(", ")),
             m_strength->text().isEmpty() ? tr("unavailable") : tr("%1 dBm").arg(m_peak, 0, 'f', 0)));
    // First contact proposes our identification immediately. A report is a
    // deliberate next action after the operator assesses readability.
    m_action->setCurrentIndex(calls.size() == 1 ? 2 : 4);
    prepare();
    if (calls.isEmpty() && m_draft && m_autoReply->isChecked() && !m_autoSpent) {
        m_autoCandidate = m_reply->toPlainText();
        m_autoAge.start();
        m_quiet.invalidate();
        m_status->setText(tr("Auto clarification pending: waiting for quiet RX. Uncheck Auto reply or press Stop to cancel."));
    }
    refresh();
}
void QsoTrialDialog::prepare()
{
    const QString own = m_own->text().trimmed().toUpper();
    const QString other = m_other->text().trimmed().toUpper();
    if (!qsoCallsignValid(own)) { m_status->setText(tr("Enter your complete callsign.")); return; }
    const int action = m_action->currentIndex();
    if ((action == 2 || action == 3 || action == 5) && (!qsoCallsignValid(other) || other == own)) {
        m_status->setText(tr("Verify a complete caller callsign, or choose Ask callsign again.")); return;
    }
    QString reply;
    switch (action) {
    case 0: reply = tr("Is this frequency in use? This is %1.").arg(own); break;
    case 1: reply = tr("CQ CQ CQ. This is %1, %1, calling CQ and listening.").arg(own); break;
    case 2: reply = tr("%1, this is %2, %2. Over.").arg(other, own); break;
    case 3:
        if (m_readability->currentIndex() == 0 || m_strength->text().trimmed().isEmpty()) {
            m_status->setText(tr("Choose readability and verify signal strength before preparing a report.")); return;
        }
        reply = tr("%1, this is %2. You are %3 and %4. How do you copy? Over.")
            .arg(other, own).arg(m_readability->currentIndex()).arg(m_strength->text().trimmed()); break;
    case 4: reply = tr("Station calling, please say your callsign again phonetically. This is %1. Over.").arg(own); break;
    case 5: reply = tr("%1, thank you for the contact. 73. This is %2, clear.").arg(other, own); break;
    }
    m_listening = false;
    m_waiting = false;
    m_reply->setPlainText(reply);
    m_draft = true;
    m_confirm->setChecked(false);
    m_status->setText(tr("Review the over, confirm, then approve once. Listen first before calling CQ."));
    refresh();
}
void QsoTrialDialog::invalidate()
{
    m_autoCandidate.clear();
    m_autoReply->setChecked(false);
    m_listening = m_waiting = m_resume = m_draft = false;
    m_reply->clear();
    m_other->clear();
    m_strength->clear();
    m_confirm->setChecked(false);
    m_status->setText(tr("Stopped — enable Copy Assist and use one RX in USB/LSB, with RX and TX on the same frequency."));
    refresh();
}
void QsoTrialDialog::refresh()
{
    m_listen->setEnabled(m_available && !m_blocked);
    m_prepare->setEnabled(m_available && !m_blocked);
    m_approve->setEnabled(m_available && !m_blocked && m_draft && m_confirm->isChecked()
        && !m_reply->toPlainText().trimmed().isEmpty() && m_reply->toPlainText().size() <= 4000);
}
void QsoTrialDialog::hideEvent(QHideEvent* event)
{
    invalidate();
    emit stopRequested();
    PersistentDialog::hideEvent(event);
}
}
