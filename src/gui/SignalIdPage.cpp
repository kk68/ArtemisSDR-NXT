// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SignalIdPage.h"

#include "models/RadioModel.h"

#include <QColor>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace AetherSDR {

namespace {

constexpr int kMaxLogRows = 500;
constexpr double kMinLoggedSeconds = 0.3;   // shorter blips are not logged

constexpr const char* kStyle = R"(
QWidget#SignalIdPage { background: #07101c; }
QFrame#SigPanel {
    background: qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #111d2c, stop:1 #0a1421);
    border: 1px solid #233246;
    border-radius: 7px;
}
QLabel#SigTitle { color: #d4deea; background: transparent; font-size: 16px; font-weight: 700; }
QLabel#SigMuted { color: #8d99ad; background: transparent; }
QLabel#SigSection { color: #8d99ad; background: transparent; font-size: 11px; font-weight: 700; }
QLabel#SigVerdict { color: #e6edf5; background: transparent; font-size: 20px; font-weight: 700; }
QLabel#SigEvidence {
    color: #9fb0c6; background: transparent;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QLabel#SigDot {
    background: #647187; border-radius: 6px;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px;
}
QLabel#SigError {
    color: #d2ad74; background: #211a10; border: 1px solid #4b3920;
    border-radius: 5px; padding: 7px 9px;
}
QProgressBar#SigLevel {
    background: #050b13; border: 1px solid #1c2a3b; border-radius: 4px; max-height: 12px;
}
QProgressBar#SigLevel::chunk { background: #3fa86b; border-radius: 3px; }
QTableWidget#SigLog {
    background: #050b13; color: #c4cedd; border: 1px solid #1c2a3b; border-radius: 5px;
    gridline-color: #142131;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QTableWidget#SigLog QHeaderView::section {
    background: #0d1826; color: #8d99ad; border: none; padding: 4px 6px; font-weight: 700;
}
)";

QFrame* panel(QWidget* parent)
{
    auto* f = new QFrame(parent);
    f->setObjectName(QStringLiteral("SigPanel"));
    return f;
}

QString tabFor(sigid::Kind kind)
{
    switch (kind) {
    case sigid::Kind::Dmr: return QObject::tr("Open the DMR tab");
    case sigid::Kind::Fusion: return QObject::tr("Open the Fusion tab");
    case sigid::Kind::Gmsk4800: return QObject::tr("Try the D-STAR tab");
    case sigid::Kind::Afsk1200: return QObject::tr("Open the APRS tab");
    default: return QString();
    }
}

QString lengthText(double s)
{
    return s < 60.0 ? QStringLiteral("%1 s").arg(s, 0, 'f', 1)
                    : QStringLiteral("%1:%2").arg(static_cast<int>(s) / 60)
                          .arg(static_cast<int>(s) % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

SignalIdPage::SignalIdPage(RadioModel* radio, QWidget* parent)
    : QWidget(parent)
    , m_radio(radio)
{
    setObjectName(QStringLiteral("SignalIdPage"));
    setAccessibleName(tr("Signal identification"));
    setStyleSheet(QString::fromLatin1(kStyle));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    // Header.
    auto* header = panel(this);
    auto* hl = new QHBoxLayout(header);
    hl->setContentsMargins(16, 10, 16, 10);
    hl->setSpacing(12);
    auto* title = new QLabel(tr("Signal ID"), header);
    title->setObjectName(QStringLiteral("SigTitle"));
    hl->addWidget(title);
    auto* sub = new QLabel(tr("What is transmitting on slice A"), header);
    sub->setObjectName(QStringLiteral("SigMuted"));
    hl->addWidget(sub);
    hl->addStretch(1);
    m_dot = new QLabel(header);
    m_dot->setObjectName(QStringLiteral("SigDot"));
    hl->addWidget(m_dot);
    m_state = new QLabel(tr("Stopped"), header);
    m_state->setObjectName(QStringLiteral("StatusValue"));
    m_state->setMinimumWidth(90);
    hl->addWidget(m_state);
    m_channel = new QLabel(header);
    m_channel->setObjectName(QStringLiteral("SigMuted"));
    m_channel->setMinimumWidth(200);
    m_channel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hl->addWidget(m_channel);
    m_startStop = new QPushButton(tr("Start"), header);
    m_startStop->setFixedWidth(92);
    m_startStop->setMinimumHeight(40);
    m_startStop->setAccessibleName(tr("Start signal identification"));
    connect(m_startStop, &QPushButton::clicked, this, &SignalIdPage::startStop);
    hl->addWidget(m_startStop);
    root->addWidget(header);

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("SigError"));
    m_error->setWordWrap(true);
    m_error->hide();
    root->addWidget(m_error);

    // Channel level and the latest verdict.
    auto* now = panel(this);
    auto* nl = new QVBoxLayout(now);
    nl->setContentsMargins(16, 10, 16, 12);
    nl->setSpacing(6);
    auto* levelRow = new QHBoxLayout;
    levelRow->setSpacing(10);
    auto* levelName = new QLabel(tr("CHANNEL"), now);
    levelName->setObjectName(QStringLiteral("SigSection"));
    levelName->setFixedWidth(70);
    levelRow->addWidget(levelName);
    m_level = new QProgressBar(now);
    m_level->setObjectName(QStringLiteral("SigLevel"));
    m_level->setRange(0, 40);
    m_level->setTextVisible(false);
    m_level->setAccessibleName(tr("Channel level over the noise floor"));
    levelRow->addWidget(m_level, 1);
    m_levelText = new QLabel(now);
    m_levelText->setObjectName(QStringLiteral("SigMuted"));
    m_levelText->setMinimumWidth(260);
    levelRow->addWidget(m_levelText);
    nl->addLayout(levelRow);

    auto* lastName = new QLabel(tr("LAST SIGNAL"), now);
    lastName->setObjectName(QStringLiteral("SigSection"));
    nl->addSpacing(4);
    nl->addWidget(lastName);
    auto* verdictRow = new QHBoxLayout;
    m_verdict = new QLabel(QStringLiteral("—"), now);
    m_verdict->setObjectName(QStringLiteral("SigVerdict"));
    m_verdict->setWordWrap(true);
    m_verdict->setTextInteractionFlags(Qt::TextSelectableByMouse);
    verdictRow->addWidget(m_verdict, 1);
    m_confidence = new QLabel(now);
    m_confidence->setObjectName(QStringLiteral("SigMuted"));
    verdictRow->addWidget(m_confidence);
    m_openTab = new QPushButton(now);
    m_openTab->hide();
    connect(m_openTab, &QPushButton::clicked, this, [this] { emit openModeTab(m_lastKind); });
    verdictRow->addWidget(m_openTab);
    nl->addLayout(verdictRow);
    m_evidence = new QLabel(tr("Press Start, then tune slice A to the signal. "
                               "Each transmission is identified when it ends."), now);
    m_evidence->setObjectName(QStringLiteral("SigEvidence"));
    m_evidence->setWordWrap(true);
    m_evidence->setTextInteractionFlags(Qt::TextSelectableByMouse);
    nl->addWidget(m_evidence);
    root->addWidget(now);

    // Log.
    auto* logPanel = panel(this);
    auto* ll = new QVBoxLayout(logPanel);
    ll->setContentsMargins(12, 10, 12, 10);
    ll->setSpacing(8);
    auto* logTitle = new QLabel(tr("Signals heard"), logPanel);
    logTitle->setObjectName(QStringLiteral("SigTitle"));
    ll->addWidget(logTitle);
    m_log = new QTableWidget(0, 6, logPanel);
    m_log->setObjectName(QStringLiteral("SigLog"));
    m_log->setHorizontalHeaderLabels(
        {tr("Time"), tr("Type"), tr("Length"), tr("Level"), tr("Width"), tr("Details")});
    m_log->verticalHeader()->hide();
    m_log->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_log->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_log->horizontalHeader()->setStretchLastSection(true);
    m_log->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_log->setColumnWidth(0, 80);
    m_log->setColumnWidth(1, 120);
    m_log->setColumnWidth(2, 70);
    m_log->setColumnWidth(3, 70);
    m_log->setColumnWidth(4, 80);
    ll->addWidget(m_log, 1);
    root->addWidget(logPanel, 1);

    auto* footer = panel(this);
    auto* fl = new QHBoxLayout(footer);
    fl->setContentsMargins(16, 8, 16, 8);
    auto* note = new QLabel(tr("DMR, Fusion, P25 and packet are confirmed by decoding them; other modes are "
                               "inferred from bandwidth, deviation, FSK levels and symbol rate. "
                               "Unidentified blips under %1 s are not logged.").arg(kMinLoggedSeconds),
                            footer);
    note->setObjectName(QStringLiteral("SigMuted"));
    note->setWordWrap(true);
    fl->addWidget(note, 1);
    root->addWidget(footer);

    if (m_radio) {
        SignalIdSession* session = m_radio->signalIdSession();
        connect(session, &SignalIdSession::activeChanged, this, &SignalIdPage::refreshStatus);
        connect(session, &SignalIdSession::levelChanged, this, &SignalIdPage::refreshLevel);
        connect(session, &SignalIdSession::result, this, &SignalIdPage::onResult);
        connect(m_radio, &RadioModel::connectionStateChanged, this, &SignalIdPage::refreshStatus);
    }
    refreshStatus();
}

void SignalIdPage::startStop()
{
    if (!m_radio)
        return;
    m_error->hide();
    if (m_radio->signalIdSession()->active()) {
        m_radio->stopSignalId();
        return;
    }
    QString error;
    if (!m_radio->startSignalId(&error)) {
        m_error->setText(error);
        m_error->show();
    }
    refreshStatus();
}

void SignalIdPage::refreshStatus()
{
    SignalIdSession* session = m_radio ? m_radio->signalIdSession() : nullptr;
    const bool active = session && session->active();
    const bool supported = m_radio && m_radio->isConnected() && m_radio->signalIdSupported();
    m_startStop->setText(active ? tr("Stop") : tr("Start"));
    m_startStop->setAccessibleName(active ? tr("Stop signal identification")
                                          : tr("Start signal identification"));
    m_startStop->setEnabled(active || supported);
    if (!active)
        m_channel->setText(supported ? tr("Listens on slice A") : tr("Needs a connected SunSDR"));
    else
        m_channel->setText(tr("Slice A"));
    refreshLevel();
}

void SignalIdPage::refreshLevel()
{
    SignalIdSession* session = m_radio ? m_radio->signalIdSession() : nullptr;
    const bool active = session && session->active();
    QString color = QStringLiteral("#647187");
    if (!active) {
        m_state->setText(tr("Stopped"));
        m_level->setValue(0);
        m_levelText->setText(QString());
    } else if (!session->floorKnown()) {
        m_state->setText(tr("Starting"));
        color = QStringLiteral("#b78a3c");
        m_level->setValue(0);
        m_levelText->setText(tr("Measuring the noise floor..."));
    } else {
        const double over = session->levelOverFloorDb();
        m_level->setValue(static_cast<int>(std::clamp(over, 0.0, 40.0)));
        if (session->signalOn()) {
            m_state->setText(tr("Signal"));
            color = QStringLiteral("#3fa86b");
            m_levelText->setText(tr("%1 dB over the noise floor  ·  on for %2")
                                     .arg(over, 0, 'f', 0).arg(lengthText(session->signalSeconds())));
        } else {
            m_state->setText(tr("Listening"));
            color = QStringLiteral("#4a7fb5");
            m_levelText->setText(tr("%1 dB over the noise floor").arg(std::max(0.0, over), 0, 'f', 0));
        }
    }
    m_dot->setStyleSheet(QStringLiteral("background:%1;").arg(color));
}

void SignalIdPage::onResult(const SignalIdResult& r)
{
    if (m_doneIds.contains(r.id))
        return;   // a late "still on" report for a transmission already finished
    // Short bursts are logged only when identified with confidence (a P25 data
    // burst is ~100 ms); unrecognised blips are not.
    const bool loggable = r.kind != sigid::Kind::TooShort
        && (r.durationSeconds >= kMinLoggedSeconds || r.confidence >= 80);
    if (!loggable && r.id != m_liveId)
        return;
    if (!r.ongoing) {
        m_doneIds.append(r.id);
        while (m_doneIds.size() > 32)
            m_doneIds.removeFirst();
    }
    // A long transmission ends with a short last stretch: keep the verdict
    // from the stretches before it when this one says less.
    if (r.id == m_liveId && m_liveRow == 0 && m_log->rowCount() > 0
        && r.confidence < m_liveConfidence) {
        m_log->item(0, 2)->setText(lengthText(r.durationSeconds));
        if (!r.ongoing) {
            QString details = m_log->item(0, 5)->text();
            details.remove(tr("  (on air)"));
            m_log->item(0, 5)->setText(details);
            m_verdict->setText(m_verdict->text().remove(tr("  (still on)")));
            m_liveId = -1;
        }
        return;
    }

    // Latest verdict.
    m_lastKind = r.kind;
    m_verdict->setText(r.ongoing ? tr("%1  (still on)").arg(r.label) : r.label);
    m_confidence->setText(r.confidence > 0 ? tr("%1% sure").arg(r.confidence) : QString());
    QStringList lines;
    for (const QString& e : r.evidence)
        lines << QStringLiteral("·  ") + e;
    m_evidence->setText(lines.join(QLatin1Char('\n')));
    const QString tab = tabFor(r.kind);
    m_openTab->setText(tab);
    m_openTab->setVisible(!tab.isEmpty());

    // One log row per transmission, updated while it lasts.
    if (r.id != m_liveId || m_liveRow < 0 || m_liveRow >= m_log->rowCount()) {
        m_log->insertRow(0);
        for (int c = 0; c < m_log->columnCount(); ++c)
            m_log->setItem(0, c, new QTableWidgetItem);
        m_liveId = r.id;
        while (m_log->rowCount() > kMaxLogRows)
            m_log->removeRow(m_log->rowCount() - 1);
    }
    m_liveRow = 0;
    m_liveConfidence = r.confidence;
    m_log->item(0, 0)->setText(r.heard.toString(QStringLiteral("HH:mm:ss")));
    m_log->item(0, 1)->setText(r.kindName());
    m_log->item(0, 2)->setText(lengthText(r.durationSeconds));
    m_log->item(0, 3)->setText(QStringLiteral("%1 dB").arg(r.peakDb, 0, 'f', 0));
    m_log->item(0, 4)->setText(r.bandwidthHz > 0.0 ? QStringLiteral("%1 kHz").arg(r.bandwidthHz / 1000.0, 0, 'f', 1)
                                                   : QStringLiteral("—"));
    QString details = r.packets.isEmpty() ? r.label : r.packets.join(QStringLiteral("  |  "));
    if (r.ongoing)
        details += tr("  (on air)");
    m_log->item(0, 5)->setText(details);
    m_log->item(0, 5)->setToolTip(r.evidence.join(QLatin1Char('\n')));
    const QColor muted(0x8d, 0x99, 0xad);
    const bool weak = r.confidence < 50;
    for (int c = 0; c < m_log->columnCount(); ++c)
        m_log->item(0, c)->setForeground(weak ? muted : QColor(0xc4, 0xce, 0xdd));
    if (!r.ongoing)
        m_liveId = -1;
}

} // namespace AetherSDR
