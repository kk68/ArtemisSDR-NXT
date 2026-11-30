#include "ClientVstApplet.h"
#include "ClientCompKnob.h"
#include "PooDooLogo.h"
#include "Theme.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"
#include "core/vst/VstChain.h"
#include "core/vst/VstPluginScanner.h"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QHash>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace AetherSDR {

namespace {

constexpr int kRowH   = 16;
constexpr int kLedR   = 3;
constexpr int kMinRows = 1;

constexpr const char* kEditStyle =
    "QPushButton { background: {{color.background.1}}; color: {{color.text.primary}};"
    " border: 1px solid {{color.border.strong}}; border-radius: 3px;"
    " padding: 2px 10px; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: {{color.background.2}}; }";

inline QColor tok(const char* name)
{
    return ThemeManager::instance().color(QLatin1String(name));
}

QString badgeText(vst::Format format, vst::Bitness bitness)
{
    QString text = format == vst::Format::Vst2 ? QStringLiteral("VST2")
                                               : QStringLiteral("VST3");
    if (bitness == vst::Bitness::X86) text += QString::fromUtf8("\xc2\xb7" "32");
    return text;
}

} // namespace

// Compact painted list of chain entries.  Plain QWidget (no signals):
// the applet hands it callbacks, which keeps this file moc-free beyond
// the applet itself.
class VstEntryListView : public QWidget {
public:
    explicit VstEntryListView(QWidget* parent = nullptr) : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(kMinRows * kRowH);
        setAccessibleName(QStringLiteral("VST chain entries"));
        setMouseTracking(true);
    }

    void setChain(vst::VstChain* chain)
    {
        if (m_chain) disconnect(m_chain, nullptr, this, nullptr);
        m_chain = chain;
        m_selected = -1;
        if (m_chain) {
            connect(m_chain, &vst::VstChain::entriesChanged, this, [this]() { refresh(); });
            connect(m_chain, &vst::VstChain::entryStatusChanged, this, [this](int) { update(); });
        }
        refresh();
    }

    int rowCount() const { return m_chain ? static_cast<int>(m_chain->entries().size()) : 0; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto entries = m_chain ? m_chain->entries() : QList<vst::VstChain::Entry>{};

        QFont nameFont = p.font();
        nameFont.setPixelSize(10);
        QFont badgeFont = p.font();
        badgeFont.setPixelSize(8);
        badgeFont.setBold(true);

        if (entries.isEmpty()) {
            p.setFont(nameFont);
            p.setPen(tok("color.text.label"));
            p.drawText(rect(), Qt::AlignCenter, QStringLiteral("no plug-ins"));
            return;
        }

        for (int i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            const QRectF row(0, i * kRowH, width(), kRowH);
            if (i == m_selected) {
                p.setPen(Qt::NoPen);
                p.setBrush(tok("color.accent.dim"));
                p.drawRoundedRect(row.adjusted(0, 1, 0, -1), 3, 3);
            }

            QColor led = tok("color.text.disabled");
            switch (e.status) {
            case vst::EntryStatus::Ready:   led = tok("color.accent.success"); break;
            case vst::EntryStatus::Loading: led = tok("color.accent.warning"); break;
            case vst::EntryStatus::Fault:   led = tok("color.accent.danger");  break;
            default: break;
            }
            p.setPen(Qt::NoPen);
            p.setBrush(led);
            p.drawEllipse(QPointF(row.left() + 7, row.center().y()), kLedR, kLedR);

            const QString badge = badgeText(e.format, bitnessFor(e.path));
            const int badgeW = QFontMetrics(badgeFont).horizontalAdvance(badge) + 6;
            const QRectF badgeRect(row.right() - badgeW - 2, row.top() + 3, badgeW, kRowH - 6);
            p.setFont(badgeFont);
            p.setPen(tok("color.text.secondary"));
            p.drawText(badgeRect, Qt::AlignCenter, badge);

            const QRectF nameRect(row.left() + 14, row.top(), badgeRect.left() - row.left() - 16, kRowH);
            p.setFont(nameFont);
            p.setPen(e.status == vst::EntryStatus::Ready ? tok("color.text.primary")
                                                         : tok("color.text.label"));
            p.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                       QFontMetrics(nameFont).elidedText(e.name, Qt::ElideRight,
                                                         static_cast<int>(nameRect.width())));
        }
    }

    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ev->button() != Qt::LeftButton) { QWidget::mousePressEvent(ev); return; }
        const int row = rowAt(ev->position());
        m_selected = row;
        update();
        ev->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent* ev) override
    {
        const int row = rowAt(ev->position());
        if (row >= 0) openEditor(row);
    }

    void contextMenuEvent(QContextMenuEvent* ev) override
    {
        if (!m_chain) return;
        const int row = rowAt(ev->pos());
        const auto entries = m_chain->entries();
        if (row < 0 || row >= entries.size()) return;
        m_selected = row;
        update();

        QMenu menu(this);
        auto* header = menu.addAction(entries[row].name);
        header->setEnabled(false);
        menu.addSeparator();
        auto* bypassAct = menu.addAction(entries[row].bypassed ? QStringLiteral("Enable")
                                                               : QStringLiteral("Bypass"));
        auto* editAct   = menu.addAction(QStringLiteral("Open editor"));
        menu.addSeparator();
        auto* removeAct = menu.addAction(QStringLiteral("Remove"));
        QAction* chosen = menu.exec(ev->globalPos());
        if (!chosen) return;
        if (chosen == bypassAct)      m_chain->setEntryBypassed(row, !entries[row].bypassed);
        else if (chosen == editAct)   openEditor(row);
        else if (chosen == removeAct) m_chain->removeEntry(row);
        if (m_onChanged) m_onChanged();
    }

private:
    int rowAt(const QPointF& pos) const
    {
        const int row = static_cast<int>(pos.y()) / kRowH;
        return (row >= 0 && row < rowCount()) ? row : -1;
    }

    vst::Bitness bitnessFor(const QString& path)
    {
        auto it = m_bitness.find(path);
        if (it != m_bitness.end()) return it.value();
        const vst::Bitness b = vst::VstPluginScanner::probeBitness(path);
        m_bitness.insert(path, b);
        return b;
    }

    void openEditor(int row)
    {
        if (!m_chain) return;
        void* owner = nullptr;
#ifdef Q_OS_WIN
        if (QWidget* top = window()) owner = reinterpret_cast<void*>(top->winId());
#endif
        m_chain->openEditor(row, owner);
    }

    void refresh()
    {
        if (m_chain) for (const auto& e : m_chain->entries()) bitnessFor(e.path);
        if (m_selected >= rowCount()) m_selected = -1;
        setFixedHeight(std::max(kMinRows, rowCount()) * kRowH);
        update();
    }

public:
    std::function<void()> m_onChanged;   // applet persists after a menu edit

private:
    vst::VstChain* m_chain{nullptr};
    int            m_selected{-1};
    QHash<QString, vst::Bitness> m_bitness;
};

ClientVstApplet::ClientVstApplet(Side side, QWidget* parent)
    : QWidget(parent)
    , m_side(side)
{
    theme::setContainer(this, QStringLiteral("applet/vst"));
    buildUI();
    hide();
}

void ClientVstApplet::buildUI()
{
    auto& tm = ThemeManager::instance();
    tm.applyStyleSheet(this, "QWidget { background: transparent; }");

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 4);
    outer->setSpacing(4);

    m_logo = new PooDooLogo;
    m_logo->setMinimumHeight(40);
    m_logo->setWordmark(QString::fromUtf8("ArtemisRack\xe2\x84\xa2"));
    outer->addWidget(m_logo);

    // Enable / BYP on the left, WET knob on the right.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_enable = new QPushButton(QStringLiteral("Enable"));
        m_enable->setCheckable(true);
        m_enable->setFixedHeight(22);
        m_enable->setAccessibleName(QStringLiteral("VST chain enable"));
        applyToggleButtonStyle(m_enable, ToggleTribe::Success);
        connect(m_enable, &QPushButton::toggled, this, [this](bool on) {
            if (m_restoring || !m_chain) return;
            m_chain->setEnabled(on);
            persist();
            syncControlsFromEngine();
        });
        row->addWidget(m_enable);

        m_bypass = new QPushButton(QStringLiteral("BYP"));
        m_bypass->setCheckable(true);
        m_bypass->setFixedHeight(22);
        m_bypass->setAccessibleName(QStringLiteral("VST chain bypass"));
        applyToggleButtonStyle(m_bypass, ToggleTribe::Warning);
        connect(m_bypass, &QPushButton::toggled, this, [this](bool byp) {
            if (m_restoring || !m_chain) return;
            m_chain->setBypassed(byp);
            persist();
        });
        row->addWidget(m_bypass);
        row->addStretch();

        m_wet = new ClientCompKnob;
        m_wet->setLabel(QStringLiteral("Wet"));
        m_wet->setCenterLabelMode(true);
        m_wet->setInlineEditEnabled(false);
        m_wet->setFixedSize(38, 48);
        m_wet->setRange(0.0f, 100.0f);
        m_wet->setDefault(100.0f);
        m_wet->setValueFromNorm([](float n) { return n * 100.0f; });
        m_wet->setNormFromValue([](float v) { return v / 100.0f; });
        m_wet->setLabelFormat([](float v) {
            return QString::number(static_cast<int>(v + 0.5f)) + QStringLiteral(" %");
        });
        m_wet->setAccessibleName(QStringLiteral("VST wet mix"));
        m_wet->setToolTip(QStringLiteral(
            "Blend of processed and original audio. 100% = processed only;\n"
            "below 100% the original is mixed back, aligned to the\n"
            "plug-ins' reported latency."));
        connect(m_wet, &ClientCompKnob::valueChanged, this, [this](float pct) {
            if (m_restoring || !m_chain) return;
            m_chain->setWetMix(pct / 100.0f);
            persist();
        });
        row->addWidget(m_wet);
        outer->addLayout(row);
    }

    m_list = new VstEntryListView;
    m_list->m_onChanged = [this]() { persist(); };
    outer->addWidget(m_list);

    {
        auto* row = new QHBoxLayout;
        row->addStretch();
        m_edit = new QPushButton(QString::fromUtf8("Edit\xe2\x80\xa6"));
        m_edit->setFixedHeight(22);
        m_edit->setAccessibleName(QStringLiteral("Open the VST rack panel"));
        tm.applyStyleSheet(m_edit, kEditStyle);
        connect(m_edit, &QPushButton::clicked, this, &ClientVstApplet::editRequested);
        row->addWidget(m_edit);
        outer->addLayout(row);
    }
}

void ClientVstApplet::setAudioEngine(AudioEngine* engine)
{
    m_audio = engine;
    setChain(m_audio ? (m_side == Side::Rx ? m_audio->vstRx() : m_audio->vstTx()) : nullptr);
}

void ClientVstApplet::setChain(vst::VstChain* chain)
{
    if (m_chain) disconnect(m_chain, nullptr, this, nullptr);
    m_chain = chain;
    m_list->setChain(chain);
    if (m_chain) {
        connect(m_chain, &vst::VstChain::mastersChanged,
                this, &ClientVstApplet::syncControlsFromEngine);
    }
    syncControlsFromEngine();
}

void ClientVstApplet::persist()
{
    if (m_audio) m_audio->saveVstSettings();
}

void ClientVstApplet::syncControlsFromEngine()
{
    // Same dim treatment as the other tiles: the whole applet fades when
    // its stage is out of the path.
    const bool on = m_chain ? m_chain->isEnabled() : false;
    auto* eff = qobject_cast<QGraphicsOpacityEffect*>(graphicsEffect());
    if (!eff) {
        eff = new QGraphicsOpacityEffect(this);
        setGraphicsEffect(eff);
    }
    eff->setOpacity(on ? 1.0 : 0.55);

    m_restoring = true;
    const bool bound = m_chain != nullptr;
    m_enable->setEnabled(bound);
    m_bypass->setEnabled(bound);
    m_wet->setEnabled(bound);
    if (bound) {
        { QSignalBlocker b(m_enable); m_enable->setChecked(m_chain->isEnabled()); }
        { QSignalBlocker b(m_bypass); m_bypass->setChecked(m_chain->isBypassed()); }
        { QSignalBlocker b(m_wet);    m_wet->setValue(m_chain->wetMix() * 100.0f); }
    }
    m_restoring = false;
    m_list->update();
}

void ClientVstApplet::refreshEnableFromEngine()
{
    syncControlsFromEngine();
}

bool ClientVstApplet::isEnableChecked() const { return m_enable->isChecked(); }
bool ClientVstApplet::isBypassChecked() const { return m_bypass->isChecked(); }
int  ClientVstApplet::entryRowCount() const  { return m_list->rowCount(); }

} // namespace AetherSDR
