#include "RepeaterListPanel.h"

#include "core/ThemeManager.h"
#include "models/BandSettings.h"

#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr int kIndexRole = Qt::UserRole;
constexpr int kFreqRole = Qt::UserRole + 1;
constexpr double kMatchToleranceMhz = 0.0005;

QString offsetSign(const MemoryEntry& m)
{
    if (m.offsetDir == QLatin1String("up")) return QStringLiteral("+");
    if (m.offsetDir == QLatin1String("down")) return QStringLiteral("-");
    return QStringLiteral(" ");
}

} // namespace

RepeaterListPanel::RepeaterListPanel(QWidget* parent)
    : QWidget(parent)
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 2, 0, 0);
    root->setSpacing(2);

    auto* top = new QHBoxLayout;
    top->setSpacing(2);
    m_search = new QLineEdit;
    m_search->setPlaceholderText(QStringLiteral("Repeaters: freq, call, town"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedHeight(20);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_search,
        "QLineEdit { background: {{color.background.0}}; border: 1px solid {{color.background.1}};"
        " border-radius: 3px; font-size: 10px; padding: 0 3px; }");
    top->addWidget(m_search, 1);

    const QString toolStyle = QStringLiteral(
        "QToolButton { font-size: 9px; padding: 0 3px; }");
    m_allBandsBtn = new QToolButton;
    m_allBandsBtn->setText(QStringLiteral("All"));
    m_allBandsBtn->setCheckable(true);
    m_allBandsBtn->setFixedHeight(20);
    m_allBandsBtn->setStyleSheet(toolStyle);
    m_allBandsBtn->setToolTip(QStringLiteral(
        "Show repeaters on every band, not only the current one"));
    top->addWidget(m_allBandsBtn);

    m_moreBtn = new QToolButton;
    m_moreBtn->setText(QString::fromUtf8("\xE2\x8B\xAF")); // ⋯
    m_moreBtn->setFixedHeight(20);
    m_moreBtn->setStyleSheet(toolStyle);
    m_moreBtn->setToolTip(QStringLiteral(
        "Open the memory list to import, export (CHIRP) or edit repeaters"));
    top->addWidget(m_moreBtn);
    root->addLayout(top);

    m_list = new QListWidget;
    m_list->setUniformItemSizes(true);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setMinimumHeight(60);
    m_list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_list,
        "QListWidget { background: {{color.background.0}}; border: 1px solid {{color.background.1}};"
        " border-radius: 3px; font-family: Consolas, monospace; font-size: 11px; }"
        "QListWidget::item { padding: 0px 2px; }"
        "QListWidget::item:selected { background: {{color.accent}}; color: black; }");
    root->addWidget(m_list, 1);

    m_importBtn = new QPushButton(QStringLiteral("Import repeaters..."));
    m_importBtn->setFixedHeight(20);
    m_importBtn->setToolTip(QStringLiteral(
        "Import a RepeaterBook or CHIRP CSV export"));
    m_importBtn->hide();
    root->addWidget(m_importBtn);

    connect(m_search, &QLineEdit::textChanged, this, [this] { rebuild(); });
    connect(m_allBandsBtn, &QToolButton::toggled, this, [this] { rebuild(); });
    connect(m_moreBtn, &QToolButton::clicked, this, &RepeaterListPanel::manageRequested);
    connect(m_importBtn, &QPushButton::clicked, this, &RepeaterListPanel::importRequested);
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item) emit memoryActivated(item->data(kIndexRole).toInt());
    });
    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        if (item) emit memoryActivated(item->data(kIndexRole).toInt());
    });
}

bool RepeaterListPanel::isRepeaterMemory(const MemoryEntry& m)
{
    const QString mode = m.mode.trimmed().toUpper();
    return mode == QLatin1String("FM") || mode == QLatin1String("NFM")
        || mode == QLatin1String("DFM");
}

QString RepeaterListPanel::rowText(const MemoryEntry& m)
{
    QString text = QString::number(m.freq, 'f', 3) + QLatin1Char(' ') + offsetSign(m);
    if (m.toneMode != QLatin1String("off") && !m.toneMode.isEmpty() && m.toneValue > 0.0)
        text += QLatin1Char(' ') + QString::number(m.toneValue, 'f', 1);
    // First word of the name is the callsign for RepeaterBook imports.
    const QString call = m.name.section(QLatin1Char(' '), 0, 0);
    if (!call.isEmpty())
        text += QStringLiteral("  ") + call;
    return text;
}

void RepeaterListPanel::setMemories(const QMap<int, MemoryEntry>& memories)
{
    m_memories = memories;
    rebuild();
}

void RepeaterListPanel::setCurrentFrequency(double mhz)
{
    if (std::abs(mhz - m_currentMhz) < 1e-7)
        return;
    m_currentMhz = mhz;
    const QString band = BandSettings::bandForFrequency(mhz);
    if (band != m_currentBand) {
        m_currentBand = band;
        rebuild();
        return;
    }
    updateHighlight(true);
}

void RepeaterListPanel::rebuild()
{
    const QString needle = m_search->text().trimmed();
    const bool allBands = m_allBandsBtn->isChecked();

    QList<const MemoryEntry*> rows;
    bool anyRepeaters = false;
    for (const MemoryEntry& m : std::as_const(m_memories)) {
        if (!isRepeaterMemory(m))
            continue;
        anyRepeaters = true;
        if (!allBands && !m_currentBand.isEmpty()
            && BandSettings::bandForFrequency(m.freq) != m_currentBand)
            continue;
        if (!needle.isEmpty()) {
            const QString hay = QString::number(m.freq, 'f', 4) + QLatin1Char(' ')
                + m.name + QLatin1Char(' ') + m.group;
            if (!hay.contains(needle, Qt::CaseInsensitive))
                continue;
        }
        rows << &m;
    }
    std::sort(rows.begin(), rows.end(), [](const MemoryEntry* a, const MemoryEntry* b) {
        return a->freq < b->freq;
    });

    m_list->clear();
    for (const MemoryEntry* m : std::as_const(rows)) {
        auto* item = new QListWidgetItem(rowText(*m));
        item->setData(kIndexRole, m->index);
        item->setData(kFreqRole, m->freq);
        QString tip = m->name;
        if (!m->group.isEmpty())
            tip += QStringLiteral("\nGroup: ") + m->group;
        tip += QStringLiteral("\n%1 MHz").arg(m->freq, 0, 'f', 4);
        if (m->offsetDir == QLatin1String("up") || m->offsetDir == QLatin1String("down"))
            tip += QStringLiteral(", %1 %2 kHz").arg(offsetSign(*m))
                       .arg(m->repeaterOffset * 1000.0, 0, 'f', 0);
        if (m->toneMode != QLatin1String("off") && m->toneValue > 0.0)
            tip += QStringLiteral(", CTCSS %1 Hz").arg(m->toneValue, 0, 'f', 1);
        item->setToolTip(tip);
        m_list->addItem(item);
    }
    m_importBtn->setVisible(!anyRepeaters);
    m_list->setVisible(anyRepeaters);
    updateHighlight(true);
}

void RepeaterListPanel::updateHighlight(bool scroll)
{
    QListWidgetItem* match = nullptr;
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* item = m_list->item(i);
        if (std::abs(item->data(kFreqRole).toDouble() - m_currentMhz) < kMatchToleranceMhz) {
            match = item;
            break;
        }
    }
    const QSignalBlocker blocker(m_list);
    if (match) {
        m_list->setCurrentItem(match);
        if (scroll)
            m_list->scrollToItem(match, QAbstractItemView::PositionAtCenter);
    } else {
        m_list->clearSelection();
        m_list->setCurrentItem(nullptr);
    }
}

} // namespace AetherSDR
