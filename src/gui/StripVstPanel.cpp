#include "StripVstPanel.h"
#include "ClientCompKnob.h"
#include "EditorFramelessTitleBar.h"
#include "PooDooLogo.h"
#include "Theme.h"
#include "VstBrowserPane.h"
#include "VstRackWidget.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"
#include "core/vst/BridgeRuntime.h"
#include "core/vst/VstChain.h"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMoveEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr int kDefaultWidth  = 660;
constexpr int kDefaultHeight = 380;

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

constexpr const char* kActionStyle =
    "QPushButton { background: {{color.background.1}}; color: {{color.text.primary}};"
    " border: 1px solid {{color.border.strong}}; border-radius: 3px;"
    " padding: 3px 12px; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:checked { background: {{color.accent.dim}};"
    " border: 1px solid {{color.border.accent}}; }"
    "QPushButton:disabled { background: {{color.button.background.disabled}};"
    " color: {{color.button.foreground.disabled}};"
    " border: 1px solid {{color.button.border.disabled}}; }";

constexpr const char* kNoticeStyle =
    "QLabel { color: {{color.accent.warning}}; font-size: 11px; font-weight: bold; }";

} // namespace

StripVstPanel::StripVstPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    auto& tm = ThemeManager::instance();
    setWindowTitle(QStringLiteral("Artemis TX VST Rack"));
    tm.applyStyleSheet(this, kWindowStyle);
    resize(kDefaultWidth, kDefaultHeight);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 0, 12, 10);
    root->setSpacing(8);

    auto* titleBar = new EditorFramelessTitleBar;
    m_titleBar = titleBar;
    root->addWidget(titleBar);

    m_logo = new PooDooLogo;
    // PooDooLogo only pulses from a ClientPudu; with no VST level tap the
    // rack wordmark stays static.
    m_logo->setWordmark(QString::fromUtf8("ArtemisRack\xe2\x84\xa2"));
    m_logo->setMinimumHeight(56);
    root->addWidget(m_logo);

    // ── Master row: ON / BYP / WET / latency ────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(8);

        m_on = new QPushButton(QStringLiteral("ON"));
        m_on->setCheckable(true);
        m_on->setFixedHeight(24);
        m_on->setAccessibleName(QStringLiteral("VST chain on"));
        m_on->setToolTip(QStringLiteral("Insert the plug-in chain into the audio path"));
        applyToggleButtonStyle(m_on, ToggleTribe::Success);
        connect(m_on, &QPushButton::toggled, this, [this](bool on) {
            if (m_restoring || !m_chain) return;
            m_chain->setEnabled(on);
            persist();
            emit bypassToggled(m_side, !on);
        });
        row->addWidget(m_on);

        m_bypass = new QPushButton(QStringLiteral("BYP"));
        m_bypass->setCheckable(true);
        m_bypass->setFixedHeight(24);
        m_bypass->setAccessibleName(QStringLiteral("VST chain bypass"));
        m_bypass->setToolTip(QStringLiteral("Pass audio around every plug-in while keeping them loaded"));
        applyToggleButtonStyle(m_bypass, ToggleTribe::Warning);
        connect(m_bypass, &QPushButton::toggled, this, [this](bool byp) {
            if (m_restoring || !m_chain) return;
            m_chain->setBypassed(byp);
            persist();
            emit bypassToggled(m_side, byp);
        });
        row->addWidget(m_bypass);

        row->addSpacing(12);

        m_wet = new ClientCompKnob;
        m_wet->setLabel(QStringLiteral("Wet"));
        m_wet->setCenterLabelMode(true);
        m_wet->setFixedSize(76, 76);
        m_wet->setRange(0.0f, 100.0f);
        m_wet->setDefault(100.0f);
        m_wet->setValueFromNorm([](float n) { return n * 100.0f; });
        m_wet->setNormFromValue([](float v) { return v / 100.0f; });
        m_wet->setLabelFormat([](float v) {
            return QString::number(static_cast<int>(v + 0.5f)) + QStringLiteral(" %");
        });
        m_wet->setAccessibleName(QStringLiteral("VST wet mix"));
        m_wet->setToolTip(QStringLiteral(
            "Blend of processed and original audio.\n"
            "100% = processed only. Below 100% the original (dry) audio is\n"
            "mixed back at that level, time-aligned to the plug-ins'\n"
            "reported latency — with a denoiser like NS1 the dry leak is\n"
            "audible between words, so keep this at 100% unless you want\n"
            "a parallel-compression blend."));
        connect(m_wet, &ClientCompKnob::valueChanged, this, [this](float pct) {
            if (m_restoring || !m_chain) return;
            m_chain->setWetMix(pct / 100.0f);
            persist();
        });
        row->addWidget(m_wet);

        row->addSpacing(12);

        m_latency = new QLabel;
        m_latency->setAccessibleName(QStringLiteral("VST chain latency"));
        row->addWidget(m_latency);

        m_notice = new QLabel(QStringLiteral("VST hosting is not built in this binary"));
        m_notice->setAccessibleName(QStringLiteral("VST hosting availability"));
        tm.applyStyleSheet(m_notice, kNoticeStyle);
        m_notice->setVisible(!vst::bridgeAvailable());
        row->addWidget(m_notice);

        row->addStretch();
        root->addLayout(row);
    }

    m_rack = new VstRackWidget;
    connect(m_rack, &VstRackWidget::selectionChanged,
            this, &StripVstPanel::updateSelectionButtons);
    root->addWidget(m_rack);

    // ── Bottom row: ADD / EDIT / REMOVE ─────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);

        m_add = new QPushButton(QStringLiteral("+ ADD"));
        m_add->setCheckable(true);
        m_add->setAccessibleName(QStringLiteral("Show the plug-in browser"));
        m_add->setEnabled(vst::bridgeAvailable());
        if (!vst::bridgeAvailable())
            m_add->setToolTip(QStringLiteral("VST hosting is not built in this binary"));
        tm.applyStyleSheet(m_add, kActionStyle);
        row->addWidget(m_add);

        m_edit = new QPushButton(QStringLiteral("EDIT"));
        m_edit->setAccessibleName(QStringLiteral("Open the selected plug-in's editor"));
        m_edit->setEnabled(false);
        tm.applyStyleSheet(m_edit, kActionStyle);
        connect(m_edit, &QPushButton::clicked, this, [this]() {
            m_rack->openEditor(m_rack->selectedIndex());
        });
        row->addWidget(m_edit);

        m_remove = new QPushButton(QStringLiteral("REMOVE"));
        m_remove->setAccessibleName(QStringLiteral("Remove the selected plug-in"));
        m_remove->setEnabled(false);
        tm.applyStyleSheet(m_remove, kActionStyle);
        connect(m_remove, &QPushButton::clicked, this, [this]() {
            if (!m_chain) return;
            const int idx = m_rack->selectedIndex();
            if (idx >= 0) m_chain->removeEntry(idx);
        });
        row->addWidget(m_remove);

        row->addStretch();
        root->addLayout(row);
    }

    // The browser sits under the rack and only takes space while ADD is
    // down; its first reveal triggers the folder scan.
    m_browser = new VstBrowserPane;
    m_browser->setHostingAvailable(vst::bridgeAvailable());
    m_browser->hide();
    connect(m_add, &QPushButton::toggled, this, [this](bool show) {
        m_browser->setVisible(show);
        if (show && !m_browserScanned) {
            m_browserScanned = true;
            m_browser->rescan();
        }
    });
    connect(m_browser, &VstBrowserPane::pluginChosen, this,
            [this](const vst::PluginInfo& info) {
        if (!m_chain) return;
        const int idx = m_chain->addEntry(info);
        m_rack->setSelectedIndex(idx);
    });
    root->addWidget(m_browser, 1);

    if (m_audio) bindChain(m_audio->vstTx());
    syncControlsFromEngine();
}

StripVstPanel::~StripVstPanel() = default;

vst::VstChain* StripVstPanel::chain() const
{
    return m_chain;
}

void StripVstPanel::bindChain(vst::VstChain* chain)
{
    if (m_chain == chain) return;
    if (m_chain) disconnect(m_chain, nullptr, this, nullptr);
    m_chain = chain;
    m_rack->setChain(chain);
    if (m_chain) {
        connect(m_chain, &vst::VstChain::mastersChanged,
                this, &StripVstPanel::syncControlsFromEngine);
        // Topology edits happen inside the rack (drag / menu / Delete),
        // which knows nothing about the engine — persisting here covers
        // every path in one place.
        connect(m_chain, &vst::VstChain::entriesChanged, this, [this]() {
            updateLatency();
            persist();
        });
        connect(m_chain, &vst::VstChain::entryStatusChanged,
                this, [this](int) { updateLatency(); });
    }
}

void StripVstPanel::persist()
{
    if (m_audio) m_audio->saveVstSettings();
}

void StripVstPanel::showFor(Side side, const QString& title)
{
    m_side = side;
    if (m_audio) bindChain(side == Side::Rx ? m_audio->vstRx() : m_audio->vstTx());
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    setWindowTitle(title);
    syncControlsFromEngine();
    restoreGeometryFromSettings();
    show();
    raise();
    activateWindow();
}

void StripVstPanel::showForTx()
{
    showFor(Side::Tx, QStringLiteral("Artemis TX VST Rack"));
}

void StripVstPanel::showForRx()
{
    showFor(Side::Rx, QStringLiteral("Artemis RX VST Rack"));
}

void StripVstPanel::syncControlsFromEngine()
{
    m_restoring = true;
    const bool bound = m_chain != nullptr;
    m_on->setEnabled(bound);
    m_bypass->setEnabled(bound);
    m_wet->setEnabled(bound);
    if (bound) {
        { QSignalBlocker b(m_on);     m_on->setChecked(m_chain->isEnabled()); }
        { QSignalBlocker b(m_bypass); m_bypass->setChecked(m_chain->isBypassed()); }
        { QSignalBlocker b(m_wet);    m_wet->setValue(m_chain->wetMix() * 100.0f); }
    }
    updateLatency();
    updateSelectionButtons(m_rack->selectedIndex());
    m_restoring = false;
}

void StripVstPanel::updateLatency()
{
    if (!m_chain) { m_latency->setText(QStringLiteral("no chain")); return; }
    const int samples = m_chain->latencySamples();
    const double rate = m_chain->sampleRate();
    const double ms = rate > 0.0 ? samples * 1000.0 / rate : 0.0;
    m_latency->setText(QStringLiteral("latency %1 ms \xc2\xb7 %2 samples")
                           .arg(ms, 0, 'f', 1).arg(samples));
}

void StripVstPanel::updateSelectionButtons(int index)
{
    const bool has = m_chain && index >= 0;
    m_edit->setEnabled(has);
    m_remove->setEnabled(has);
}

void StripVstPanel::saveGeometryToSettings()
{
    if (m_restoring) return;
    AppSettings::instance().setValue(
        QStringLiteral("StripVstPanelGeometry"),
        QString::fromLatin1(saveGeometry().toBase64()));
}

void StripVstPanel::restoreGeometryFromSettings()
{
    m_restoring = true;
    const QString b64 = AppSettings::instance()
        .value(QStringLiteral("StripVstPanelGeometry"), QString()).toString();
    if (!b64.isEmpty()) restoreGeometry(QByteArray::fromBase64(b64.toLatin1()));
    m_restoring = false;
}

void StripVstPanel::closeEvent(QCloseEvent* ev)
{ saveGeometryToSettings(); QWidget::closeEvent(ev); }
void StripVstPanel::moveEvent(QMoveEvent* ev)
{ saveGeometryToSettings(); QWidget::moveEvent(ev); }
void StripVstPanel::resizeEvent(QResizeEvent* ev)
{ saveGeometryToSettings(); QWidget::resizeEvent(ev); }
void StripVstPanel::hideEvent(QHideEvent* ev)
{ saveGeometryToSettings(); QWidget::hideEvent(ev); }

} // namespace AetherSDR
