// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/YsfModemPage.h"

#include "models/DvCodecLibrary.h"
#include "models/RadioModel.h"

#include <QColor>
#include <QDesktopServices>
#include <QDir>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr int kMaxLogRows = 500;

constexpr const char* kStyle = R"(
QWidget#YsfModemPage { background: #07101c; }
QFrame#YsfPanel {
    background: qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #111d2c, stop:1 #0a1421);
    border: 1px solid #233246;
    border-radius: 7px;
}
QLabel#YsfTitle { color: #d4deea; background: transparent; font-size: 16px; font-weight: 700; }
QLabel#YsfMuted { color: #8d99ad; background: transparent; }
QLabel#YsfSection { color: #8d99ad; background: transparent; font-size: 11px; font-weight: 700; }
QLabel#YsfTalker {
    color: #e6edf5; background: transparent;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 22px; font-weight: 700;
}
QLabel#YsfDetail {
    color: #9fb0c6; background: transparent;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QLabel#YsfDot {
    background: #647187; border-radius: 6px;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px;
}
QLabel#YsfError {
    color: #d2ad74; background: #211a10; border: 1px solid #4b3920;
    border-radius: 5px; padding: 7px 9px;
}
QTableWidget#YsfLog {
    background: #050b13; color: #c4cedd; border: 1px solid #1c2a3b; border-radius: 5px;
    gridline-color: #142131;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QTableWidget#YsfLog QHeaderView::section {
    background: #0d1826; color: #8d99ad; border: none; padding: 4px 6px; font-weight: 700;
}
)";

QFrame* panel(QWidget* parent)
{
    auto* f = new QFrame(parent);
    f->setObjectName(QStringLiteral("YsfPanel"));
    return f;
}

QString durationText(qint64 ms)
{
    const qint64 s = ms / 1000;
    return s < 60 ? QStringLiteral("%1.%2 s").arg(s).arg((ms % 1000) / 100)
                  : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

QString routeText(const YsfCall& c)
{
    if (c.uplink.isEmpty() && c.downlink.isEmpty())
        return QString();
    if (c.uplink.isEmpty() || c.uplink == c.downlink)
        return c.downlink.isEmpty() ? c.uplink : c.downlink;
    if (c.downlink.isEmpty())
        return c.uplink;
    return QStringLiteral("%1 → %2").arg(c.uplink, c.downlink);
}

} // namespace

YsfModemPage::YsfModemPage(RadioModel* radio, QWidget* parent)
    : QWidget(parent)
    , m_radio(radio)
{
    setObjectName(QStringLiteral("YsfModemPage"));
    setAccessibleName(tr("System Fusion receiver"));
    setStyleSheet(QString::fromLatin1(kStyle));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    // Header: title, channel state, start/stop.
    auto* header = panel(this);
    auto* hl = new QHBoxLayout(header);
    hl->setContentsMargins(16, 10, 16, 10);
    hl->setSpacing(12);
    auto* title = new QLabel(tr("Fusion"), header);
    title->setObjectName(QStringLiteral("YsfTitle"));
    hl->addWidget(title);
    auto* mode = new QLabel(tr("System Fusion C4FM receive"), header);
    mode->setObjectName(QStringLiteral("YsfMuted"));
    hl->addWidget(mode);
    hl->addStretch(1);
    m_dot = new QLabel(header);
    m_dot->setObjectName(QStringLiteral("YsfDot"));
    hl->addWidget(m_dot);
    m_state = new QLabel(tr("Stopped"), header);
    m_state->setObjectName(QStringLiteral("StatusValue"));
    m_state->setMinimumWidth(90);
    hl->addWidget(m_state);
    m_channel = new QLabel(header);
    m_channel->setObjectName(QStringLiteral("YsfMuted"));
    m_channel->setMinimumWidth(220);
    m_channel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hl->addWidget(m_channel);
    m_startStop = new QPushButton(tr("Start"), header);
    m_startStop->setFixedWidth(92);
    m_startStop->setMinimumHeight(40);
    m_startStop->setAccessibleName(tr("Start Fusion receive"));
    connect(m_startStop, &QPushButton::clicked, this, &YsfModemPage::startStop);
    hl->addWidget(m_startStop);
    root->addWidget(header);

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("YsfError"));
    m_error->setWordWrap(true);
    m_error->hide();
    root->addWidget(m_error);

    // Now talking.
    auto* now = panel(this);
    auto* nl = new QVBoxLayout(now);
    nl->setContentsMargins(16, 10, 16, 12);
    nl->setSpacing(4);
    auto* nowName = new QLabel(tr("NOW TALKING"), now);
    nowName->setObjectName(QStringLiteral("YsfSection"));
    nl->addWidget(nowName);
    m_talker = new QLabel(QStringLiteral("—"), now);
    m_talker->setObjectName(QStringLiteral("YsfTalker"));
    m_talker->setTextInteractionFlags(Qt::TextSelectableByMouse);
    nl->addWidget(m_talker);
    m_detail = new QLabel(tr("Idle"), now);
    m_detail->setObjectName(QStringLiteral("YsfDetail"));
    nl->addWidget(m_detail);
    root->addWidget(now);

    // Call log.
    auto* logPanel = panel(this);
    auto* ll = new QVBoxLayout(logPanel);
    ll->setContentsMargins(12, 10, 12, 10);
    ll->setSpacing(8);
    auto* logTitle = new QLabel(tr("Calls heard"), logPanel);
    logTitle->setObjectName(QStringLiteral("YsfTitle"));
    ll->addWidget(logTitle);
    m_log = new QTableWidget(0, 7, logPanel);
    m_log->setObjectName(QStringLiteral("YsfLog"));
    m_log->setHorizontalHeaderLabels(
        {tr("Time"), tr("From"), tr("To"), tr("Via"), tr("Mode"), tr("Length"), tr("Notes")});
    m_log->verticalHeader()->hide();
    m_log->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_log->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_log->horizontalHeader()->setStretchLastSection(true);
    m_log->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_log->setColumnWidth(0, 80);
    m_log->setColumnWidth(1, 130);
    m_log->setColumnWidth(2, 110);
    m_log->setColumnWidth(3, 200);
    m_log->setColumnWidth(4, 60);
    m_log->setColumnWidth(5, 80);
    ll->addWidget(m_log, 1);
    root->addWidget(logPanel, 1);

    // Footer: voice codec plugin.
    auto* footer = panel(this);
    auto* fl = new QHBoxLayout(footer);
    fl->setContentsMargins(16, 8, 16, 8);
    fl->setSpacing(10);
    m_footer = new QLabel(footer);
    m_footer->setObjectName(QStringLiteral("YsfMuted"));
    fl->addWidget(m_footer, 1);
    auto* codecs = new QPushButton(tr("Open codec folder..."), footer);
    codecs->setToolTip(tr("Speech needs a voice codec plugin, which ArtemisSDR-NXT does not include. "
                          "Put %1 in this folder, then press Start again. "
                          "See docs/dv-codec-plugins.md.").arg(DvCodecLibrary::fileName()));
    connect(codecs, &QPushButton::clicked, this, [] {
        const QString folder = DvCodecLibrary::installFolder();
        if (folder.isEmpty())
            return;
        QDir().mkpath(folder);
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    });
    fl->addWidget(codecs);
    root->addWidget(footer);

    m_tick = new QTimer(this);
    m_tick->setInterval(250);
    connect(m_tick, &QTimer::timeout, this, &YsfModemPage::refreshLive);

    if (m_radio) {
        YsfHostSession* session = m_radio->ysfHostSession();
        connect(session, &YsfHostSession::statusChanged, this, &YsfModemPage::refreshStatus);
        connect(session, &YsfHostSession::activeChanged, this, &YsfModemPage::refreshStatus);
        connect(session, &YsfHostSession::callUpdated, this, &YsfModemPage::onCall);
        connect(session, &YsfHostSession::channelActivity, this,
                [this](const QDateTime& start, const QDateTime& end, int dgid) {
            m_log->insertRow(0);
            const QStringList cells{
                start.toString(QStringLiteral("HH:mm:ss")), tr("C4FM signal"), QStringLiteral("—"),
                QStringLiteral("—"), QStringLiteral("—"), durationText(start.msecsTo(end)),
                tr("no call") + (dgid >= 0 ? tr(", DG-ID %1").arg(dgid) : QString())};
            for (int c = 0; c < cells.size(); ++c) {
                auto* item = new QTableWidgetItem(cells[c]);
                item->setForeground(QColor(0x8d, 0x99, 0xad));
                m_log->setItem(0, c, item);
            }
            while (m_log->rowCount() > kMaxLogRows)
                m_log->removeRow(m_log->rowCount() - 1);
        });
        connect(m_radio, &RadioModel::connectionStateChanged, this, &YsfModemPage::refreshStatus);
    }
    refreshStatus();
}

void YsfModemPage::startStop()
{
    if (!m_radio)
        return;
    m_error->hide();
    if (m_radio->ysfHostSession()->active()) {
        m_radio->stopYsfHostReceive();
        return;
    }
    QString error;
    if (!m_radio->startYsfHostReceive(&error)) {
        m_error->setText(error);
        m_error->show();
    }
    refreshStatus();
}

void YsfModemPage::refreshStatus()
{
    YsfHostSession* session = m_radio ? m_radio->ysfHostSession() : nullptr;
    const bool active = session && session->active();
    const bool supported = m_radio && m_radio->isConnected() && m_radio->ysfHostReceiveSupported();
    m_startStop->setText(active ? tr("Stop") : tr("Start"));
    m_startStop->setAccessibleName(active ? tr("Stop Fusion receive") : tr("Start Fusion receive"));
    m_startStop->setEnabled(active || supported);

    QString color = QStringLiteral("#647187");
    if (!active) {
        m_state->setText(tr("Stopped"));
        m_channel->setText(supported ? tr("Receives on slice A") : tr("Needs a connected SunSDR"));
    } else if (!session->locked()) {
        m_state->setText(tr("Searching"));
        color = QStringLiteral("#b78a3c");
        const QDateTime heard = session->lastHeard();
        m_channel->setText(heard.isValid()
            ? tr("Last heard %1").arg(heard.toString(QStringLiteral("HH:mm:ss")))
            : tr("Slice A  ·  no Fusion signal yet"));
    } else {
        m_state->setText(tr("Locked"));
        color = QStringLiteral("#3fa86b");
        QString text = tr("C4FM");
        if (session->dgid() >= 0)
            text += tr("  ·  DG-ID %1").arg(session->dgid());
        if (session->inverted())
            text += tr("  ·  inverted");
        m_channel->setText(text);
    }
    m_dot->setStyleSheet(QStringLiteral("background:%1;").arg(color));

    m_footer->setText(session && !session->voiceStatus().isEmpty()
        ? session->voiceStatus()
        : tr("Callsigns are decoded in the app; speech needs a codec plugin"));

    if (!active) {
        m_hasCall = false;
        m_liveRow = nullptr;
        refreshLive();
    }
}

void YsfModemPage::onCall(const YsfCall& call)
{
    m_live = call;
    m_hasCall = !call.ended;

    // One log row per call, updated in place until it ends.
    if (!m_liveRow) {
        m_log->insertRow(0);
        for (int c = 0; c < m_log->columnCount(); ++c)
            m_log->setItem(0, c, new QTableWidgetItem);
        m_liveRow = m_log->item(0, 0);
        while (m_log->rowCount() > kMaxLogRows)
            m_log->removeRow(m_log->rowCount() - 1);
    }
    const int row = m_liveRow->row();
    m_log->item(row, 0)->setText(call.started.toString(QStringLiteral("HH:mm:ss")));
    m_log->item(row, 1)->setText(call.source.isEmpty() ? tr("(waiting)") : call.source);
    m_log->item(row, 2)->setText(call.destination.isEmpty() ? QStringLiteral("—") : call.destination);
    const QString route = routeText(call);
    m_log->item(row, 3)->setText(route.isEmpty() ? (call.repeater ? tr("repeater") : tr("direct")) : route);
    m_log->item(row, 4)->setText(call.modeName());
    const qint64 ms = call.ended && call.finished.isValid()
        ? call.started.msecsTo(call.finished) : call.started.msecsTo(QDateTime::currentDateTime());
    m_log->item(row, 5)->setText(durationText(ms));
    QStringList notes;
    notes << tr("DG-ID %1").arg(call.dgid);
    if (call.dataType == 3) notes << tr("VW voice not decoded yet");
    if (call.dataType == 0) notes << tr("V/D 1 voice not decoded yet");
    if (call.ended && !call.terminated) notes << tr("faded / no end");
    if (!call.ended) notes << tr("on air");
    m_log->item(row, 6)->setText(notes.join(QStringLiteral(", ")));

    if (call.ended)
        m_liveRow = nullptr;
    refreshLive();
}

void YsfModemPage::refreshLive()
{
    if (!m_hasCall) {
        m_talker->setText(QStringLiteral("—"));
        m_detail->setText(tr("Idle"));
        if (m_tick->isActive())
            m_tick->stop();
        return;
    }
    const YsfCall& c = m_live;
    m_talker->setText(c.source.isEmpty() ? tr("Receiving...") : c.source);
    const qint64 ms = c.started.msecsTo(QDateTime::currentDateTime());
    QStringList parts;
    if (!c.destination.isEmpty())
        parts << tr("to %1").arg(c.destination);
    const QString route = routeText(c);
    if (!route.isEmpty())
        parts << tr("via %1").arg(route);
    parts << c.modeName() << tr("DG-ID %1").arg(c.dgid) << durationText(ms);
    m_detail->setText(parts.join(QStringLiteral("  ·  ")));
    if (m_liveRow)
        m_log->item(m_liveRow->row(), 5)->setText(durationText(ms));
    if (!m_tick->isActive())
        m_tick->start();
}

} // namespace AetherSDR
