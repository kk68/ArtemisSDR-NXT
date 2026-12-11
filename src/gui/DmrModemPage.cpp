// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/DmrModemPage.h"

#include "core/AppSettings.h"
#include "models/DvCodecLibrary.h"
#include "models/RadioModel.h"

#include <QColor>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr int kMaxLogRows = 500;
constexpr const char* kIdListKey = "DmrIdListPath";

constexpr const char* kStyle = R"(
QWidget#DmrModemPage { background: #07101c; }
QFrame#DmrPanel {
    background: qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #111d2c, stop:1 #0a1421);
    border: 1px solid #233246;
    border-radius: 7px;
}
QLabel#DmrTitle { color: #d4deea; background: transparent; font-size: 16px; font-weight: 700; }
QLabel#DmrMuted { color: #8d99ad; background: transparent; }
QLabel#DmrSlotName { color: #8d99ad; background: transparent; font-size: 11px; font-weight: 700; }
QLabel#DmrTalker {
    color: #e6edf5; background: transparent;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 18px; font-weight: 700;
}
QLabel#DmrDetail {
    color: #9fb0c6; background: transparent;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QLabel#DmrDot {
    background: #647187; border-radius: 6px;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px;
}
QLabel#DmrError {
    color: #d2ad74; background: #211a10; border: 1px solid #4b3920;
    border-radius: 5px; padding: 7px 9px;
}
QTableWidget#DmrLog {
    background: #050b13; color: #c4cedd; border: 1px solid #1c2a3b; border-radius: 5px;
    gridline-color: #142131;
    font-family: "SF Mono", "Menlo", "Consolas", monospace; font-size: 12px;
}
QTableWidget#DmrLog QHeaderView::section {
    background: #0d1826; color: #8d99ad; border: none; padding: 4px 6px; font-weight: 700;
}
)";

QFrame* panel(QWidget* parent)
{
    auto* f = new QFrame(parent);
    f->setObjectName(QStringLiteral("DmrPanel"));
    return f;
}

QString slotLabel(int slot) { return slot == 0 ? QStringLiteral("TS1") : QStringLiteral("TS2"); }

QString durationText(qint64 ms)
{
    const qint64 s = ms / 1000;
    return s < 60 ? QStringLiteral("%1.%2 s").arg(s).arg((ms % 1000) / 100)
                  : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

DmrModemPage::DmrModemPage(RadioModel* radio, QWidget* parent)
    : QWidget(parent)
    , m_radio(radio)
{
    setObjectName(QStringLiteral("DmrModemPage"));
    setAccessibleName(tr("DMR receiver"));
    setStyleSheet(QString::fromLatin1(kStyle));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    // Header: title, channel state, start/stop.
    auto* header = panel(this);
    auto* hl = new QHBoxLayout(header);
    hl->setContentsMargins(16, 10, 16, 10);
    hl->setSpacing(12);
    auto* title = new QLabel(tr("DMR"), header);
    title->setObjectName(QStringLiteral("DmrTitle"));
    hl->addWidget(title);
    auto* mode = new QLabel(tr("Tier II receive"), header);
    mode->setObjectName(QStringLiteral("DmrMuted"));
    hl->addWidget(mode);
    hl->addStretch(1);
    m_dot = new QLabel(header);
    m_dot->setObjectName(QStringLiteral("DmrDot"));
    hl->addWidget(m_dot);
    m_state = new QLabel(tr("Stopped"), header);
    m_state->setObjectName(QStringLiteral("StatusValue"));
    m_state->setMinimumWidth(90);
    hl->addWidget(m_state);
    m_channel = new QLabel(header);
    m_channel->setObjectName(QStringLiteral("DmrMuted"));
    m_channel->setMinimumWidth(220);
    m_channel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hl->addWidget(m_channel);
    m_startStop = new QPushButton(tr("Start"), header);
    m_startStop->setFixedWidth(92);
    m_startStop->setMinimumHeight(40);
    m_startStop->setAccessibleName(tr("Start DMR receive"));
    connect(m_startStop, &QPushButton::clicked, this, &DmrModemPage::startStop);
    hl->addWidget(m_startStop);
    root->addWidget(header);

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("DmrError"));
    m_error->setWordWrap(true);
    m_error->hide();
    root->addWidget(m_error);

    // Now talking, one panel per time slot.
    auto* slotRow = new QHBoxLayout;
    slotRow->setSpacing(10);
    for (int s = 0; s < 2; ++s) {
        auto* p = panel(this);
        auto* pl = new QVBoxLayout(p);
        pl->setContentsMargins(16, 10, 16, 12);
        pl->setSpacing(4);
        auto* name = new QLabel(s == 0 ? tr("TIME SLOT 1") : tr("TIME SLOT 2"), p);
        name->setObjectName(QStringLiteral("DmrSlotName"));
        pl->addWidget(name);
        m_slotTalker[s] = new QLabel(QStringLiteral("—"), p);
        m_slotTalker[s]->setObjectName(QStringLiteral("DmrTalker"));
        m_slotTalker[s]->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pl->addWidget(m_slotTalker[s]);
        m_slotDetail[s] = new QLabel(tr("Idle"), p);
        m_slotDetail[s]->setObjectName(QStringLiteral("DmrDetail"));
        pl->addWidget(m_slotDetail[s]);
        slotRow->addWidget(p, 1);
    }
    root->addLayout(slotRow);

    // Call log.
    auto* logPanel = panel(this);
    auto* ll = new QVBoxLayout(logPanel);
    ll->setContentsMargins(12, 10, 12, 10);
    ll->setSpacing(8);
    auto* logTitle = new QLabel(tr("Calls heard"), logPanel);
    logTitle->setObjectName(QStringLiteral("DmrTitle"));
    ll->addWidget(logTitle);
    m_log = new QTableWidget(0, 6, logPanel);
    m_log->setObjectName(QStringLiteral("DmrLog"));
    m_log->setHorizontalHeaderLabels({tr("Time"), tr("Slot"), tr("From"), tr("To"), tr("Length"), tr("Notes")});
    m_log->verticalHeader()->hide();
    m_log->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_log->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_log->setShowGrid(false);
    m_log->setWordWrap(false);
    m_log->horizontalHeader()->setStretchLastSection(true);
    m_log->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_log->setColumnWidth(0, 80);
    m_log->setColumnWidth(1, 50);
    m_log->setColumnWidth(2, 230);
    m_log->setColumnWidth(3, 200);
    m_log->setColumnWidth(4, 80);
    ll->addWidget(m_log, 1);
    root->addWidget(logPanel, 1);

    // Footer: radio ID list and voice codec plugin.
    auto* footer = panel(this);
    auto* fl = new QHBoxLayout(footer);
    fl->setContentsMargins(16, 8, 16, 8);
    fl->setSpacing(10);
    m_directory = new QLabel(footer);
    m_directory->setObjectName(QStringLiteral("DmrMuted"));
    fl->addWidget(m_directory, 1);
    auto* loadIds = new QPushButton(tr("Load ID list..."), footer);
    loadIds->setToolTip(tr("Show callsigns instead of radio ID numbers. Use RadioID.net's "
                           "user.csv or a DMRIds.dat file."));
    connect(loadIds, &QPushButton::clicked, this, &DmrModemPage::loadIdList);
    fl->addWidget(loadIds);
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
    connect(m_tick, &QTimer::timeout, this, &DmrModemPage::refreshLive);

    if (m_radio) {
        DmrHostSession* session = m_radio->dmrHostSession();
        connect(session, &DmrHostSession::statusChanged, this, &DmrModemPage::refreshStatus);
        connect(session, &DmrHostSession::activeChanged, this, &DmrModemPage::refreshStatus);
        connect(session, &DmrHostSession::callUpdated, this, &DmrModemPage::onCall);
        connect(session, &DmrHostSession::channelActivity, this,
                [this](const QDateTime& start, const QDateTime& end, int cc, bool repeater) {
            m_log->insertRow(0);
            const QStringList cells{
                start.toString(QStringLiteral("HH:mm:ss")), QStringLiteral("—"),
                repeater ? tr("Repeater") : tr("DMR signal"), QStringLiteral("—"),
                durationText(start.msecsTo(end)),
                (repeater ? tr("beacon / idle, no call") : tr("no call"))
                    + (cc >= 0 ? tr(", CC %1").arg(cc) : QString())};
            for (int c = 0; c < cells.size(); ++c) {
                auto* item = new QTableWidgetItem(cells[c]);
                item->setForeground(QColor(0x8d, 0x99, 0xad));
                m_log->setItem(0, c, item);
            }
            while (m_log->rowCount() > kMaxLogRows)
                m_log->removeRow(m_log->rowCount() - 1);
        });
        connect(m_radio, &RadioModel::connectionStateChanged, this, &DmrModemPage::refreshStatus);

        const QString saved = AppSettings::instance().value(kIdListKey, QString()).toString();
        if (!saved.isEmpty() && QFileInfo::exists(saved))
            session->loadIdDirectory(saved);
    }
    refreshStatus();
}

void DmrModemPage::startStop()
{
    if (!m_radio)
        return;
    m_error->hide();
    if (m_radio->dmrHostSession()->active()) {
        m_radio->stopDmrHostReceive();
        return;
    }
    QString error;
    if (!m_radio->startDmrHostReceive(&error)) {
        m_error->setText(error);
        m_error->show();
    }
    refreshStatus();
}

void DmrModemPage::loadIdList()
{
    if (!m_radio)
        return;
    const QString start = AppSettings::instance().value(kIdListKey, QString()).toString();
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Load DMR radio ID list"), start,
        tr("ID lists (*.csv *.dat *.txt);;All files (*)"));
    if (path.isEmpty())
        return;
    QString error;
    if (m_radio->dmrHostSession()->loadIdDirectory(path, &error) <= 0) {
        m_error->setText(error);
        m_error->show();
        return;
    }
    m_error->hide();
    AppSettings::instance().setValue(kIdListKey, path);
    refreshStatus();
}

void DmrModemPage::refreshStatus()
{
    DmrHostSession* session = m_radio ? m_radio->dmrHostSession() : nullptr;
    const bool active = session && session->active();
    const bool supported = m_radio && m_radio->isConnected() && m_radio->dmrHostReceiveSupported();
    m_startStop->setText(active ? tr("Stop") : tr("Start"));
    m_startStop->setAccessibleName(active ? tr("Stop DMR receive") : tr("Start DMR receive"));
    m_startStop->setEnabled(active || supported);

    QString color = QStringLiteral("#647187");
    if (!active) {
        m_state->setText(tr("Stopped"));
        m_channel->setText(supported ? tr("Receives on slice A")
                                     : tr("Needs a connected SunSDR"));
    } else if (!session->locked()) {
        m_state->setText(tr("Searching"));
        color = QStringLiteral("#b78a3c");
        const QDateTime heard = session->lastHeard();
        if (heard.isValid()) {
            QString text = tr("Last heard %1").arg(heard.toString(QStringLiteral("HH:mm:ss")));
            if (session->colorCode() >= 0)
                text += tr("  ·  CC %1").arg(session->colorCode());
            m_channel->setText(text);
        } else {
            m_channel->setText(tr("Slice A  ·  no DMR signal yet"));
        }
    } else {
        m_state->setText(tr("Locked"));
        color = QStringLiteral("#3fa86b");
        QString text = session->repeater() ? tr("Repeater") : tr("Direct / simplex");
        if (session->colorCode() >= 0)
            text += tr("  ·  CC %1").arg(session->colorCode());
        if (session->inverted())
            text += tr("  ·  inverted");
        m_channel->setText(text);
    }
    m_dot->setStyleSheet(QStringLiteral("background:%1;").arg(color));

    const int ids = session ? session->directorySize() : 0;
    QString footer = ids > 0
        ? tr("Callsigns: %1 radio IDs loaded").arg(QLocale().toString(ids))
        : tr("Callsigns: no ID list loaded, radio IDs are shown as numbers");
    if (session && !session->voiceStatus().isEmpty())
        footer += QStringLiteral("    ·    ") + session->voiceStatus();
    m_directory->setText(footer);

    if (!active) {
        for (int s = 0; s < 2; ++s) {
            m_hasCall[s] = false;
            m_liveRow[s] = nullptr;
        }
        refreshLive();
    }
}

QString DmrModemPage::describeStation(quint32 id) const
{
    const QString call = m_radio ? m_radio->dmrHostSession()->callsignFor(id) : QString();
    return call.isEmpty() ? QString::number(id) : QStringLiteral("%1 (%2)").arg(call).arg(id);
}

QString DmrModemPage::describeTarget(const DmrCall& call) const
{
    if (!call.hasIds)
        return QStringLiteral("?");
    return call.group ? tr("TG %1").arg(call.destination) : describeStation(call.destination);
}

void DmrModemPage::onCall(const DmrCall& call)
{
    const int s = call.slot & 1;
    m_live[s] = call;
    m_hasCall[s] = !call.ended;

    // One log row per call, updated in place until it ends.
    if (!m_liveRow[s]) {
        m_log->insertRow(0);
        for (int c = 0; c < m_log->columnCount(); ++c)
            m_log->setItem(0, c, new QTableWidgetItem);
        m_liveRow[s] = m_log->item(0, 0);
        while (m_log->rowCount() > kMaxLogRows)
            m_log->removeRow(m_log->rowCount() - 1);
    }
    const int row = m_liveRow[s]->row();
    m_log->item(row, 0)->setText(call.started.toString(QStringLiteral("HH:mm:ss")));
    m_log->item(row, 1)->setText(slotLabel(s));
    m_log->item(row, 2)->setText(call.hasIds ? describeStation(call.source) : tr("(waiting for ID)"));
    m_log->item(row, 3)->setText(describeTarget(call));
    const qint64 ms = call.ended && call.finished.isValid()
        ? call.started.msecsTo(call.finished) : call.started.msecsTo(QDateTime::currentDateTime());
    m_log->item(row, 4)->setText(durationText(ms));
    QStringList notes;
    if (call.colorCode >= 0) notes << tr("CC %1").arg(call.colorCode);
    if (call.encrypted) notes << tr("encrypted");
    if (call.ended && !call.terminated) notes << tr("faded / no end");
    if (!call.ended) notes << tr("on air");
    m_log->item(row, 5)->setText(notes.join(QStringLiteral(", ")));

    if (call.ended)
        m_liveRow[s] = nullptr;
    refreshLive();
}

void DmrModemPage::refreshLive()
{
    bool any = false;
    for (int s = 0; s < 2; ++s) {
        if (!m_hasCall[s]) {
            m_slotTalker[s]->setText(QStringLiteral("—"));
            m_slotDetail[s]->setText(tr("Idle"));
            continue;
        }
        any = true;
        const DmrCall& c = m_live[s];
        m_slotTalker[s]->setText(c.hasIds ? describeStation(c.source) : tr("Receiving..."));
        const qint64 ms = c.started.msecsTo(QDateTime::currentDateTime());
        QString detail = tr("to %1  ·  %2").arg(describeTarget(c), durationText(ms));
        if (c.colorCode >= 0) detail += tr("  ·  CC %1").arg(c.colorCode);
        if (c.encrypted) detail += tr("  ·  encrypted");
        m_slotDetail[s]->setText(detail);
        if (m_liveRow[s])
            m_log->item(m_liveRow[s]->row(), 4)->setText(durationText(ms));
    }
    if (any && !m_tick->isActive()) m_tick->start();
    else if (!any && m_tick->isActive()) m_tick->stop();
}

} // namespace AetherSDR
