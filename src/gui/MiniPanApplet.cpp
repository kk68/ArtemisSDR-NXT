#include "gui/MiniPanApplet.h"

#include "gui/MiniPanScope.h"
#include "core/MiniPanSettings.h"

#include <QVBoxLayout>
#include <QShowEvent>
#include <QHideEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QActionGroup>

#include <algorithm>

namespace AetherSDR {

MiniPanApplet::MiniPanApplet(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("miniPanApplet");   // addressable for automation/tests
    setAccessibleName(tr("Mini waterfall"));
    setAccessibleDescription(
        tr("Narrow rolling waterfall centred on the active VFO's receive passband. "
           "Right-click to choose zoom span and signal brightness."));

    // The scope fills the tile. The frequency readout is drawn INSIDE it, on
    // the same row as the ±span labels — it used to be a QLabel above the
    // scope, and that row was dead space above an already-short display.
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(0);

    m_scope = new MiniPanScope(this);
    m_scope->setObjectName("miniPanScope");
    m_scope->setDbmRange(-130.0f, -40.0f);
    layout->addWidget(m_scope, 1);

    // MiniPanSettings owns the validation, so a hand-edited value can only ever
    // be one of the two spans the menu offers.
    m_spanKHz = MiniPanSettings::spanKHz();
    m_scope->setSpanKHz(m_spanKHz);
    m_signalBrightness = MiniPanSettings::signalBrightness();
    m_scope->setSignalBrightness(m_signalBrightness);
}

QSize MiniPanApplet::sizeHint() const
{
    // 260 is the applet panel's fixed width — also the width it has in Minimal
    // Mode. Each row is resampled to the scope's width, so the useful detail
    // is set by the MAIN pan's bin width, not by this number.
    return {260, 150};
}

void MiniPanApplet::setVfoMhz(double mhz)
{
    m_vfoMhz = mhz;
    if (m_scope) m_scope->setVfoMhz(mhz);
}

void MiniPanApplet::setSpanKHz(double kHz)
{
    applySpanKHz(kHz, /*persistAndEmit=*/false);
}

void MiniPanApplet::setPassbandHz(int lowHz, int highHz)
{
    if (m_scope) m_scope->setPassbandHz(lowHz, highHz);
}

void MiniPanApplet::setSliceId(int sliceId, const QString& perClientLetter)
{
    if (m_scope) m_scope->setSliceId(sliceId, perClientLetter);
}

void MiniPanApplet::applySpanKHz(double kHz, bool persistAndEmit)
{
    m_spanKHz = kHz;
    if (m_scope) m_scope->setSpanKHz(kHz);
    if (persistAndEmit) {
        MiniPanSettings::setSpanKHz(kHz);
        emit spanChanged(kHz);   // the next frame re-slices to the new window
    }
}

void MiniPanApplet::applySignalBrightness(double gain, bool persist)
{
    m_signalBrightness = gain;
    if (m_scope) {
        m_scope->setSignalBrightness(gain);
    }
    if (persist) {
        MiniPanSettings::setSignalBrightness(gain);
    }
}

void MiniPanApplet::contextMenuEvent(QContextMenuEvent* e)
{
    // Float / dock / always-on-top / close all live on the standard
    // ContainerTitleBar this applet is wrapped in — duplicating them here would
    // be a second, drifting copy of framework behaviour.
    QMenu menu(this);
    auto* spanGroup = new QActionGroup(&menu);
    spanGroup->setExclusive(true);
    const auto addSpan = [&](const QString& text, double kHz) {
        QAction* a = menu.addAction(text);
        a->setCheckable(true);
        a->setChecked(qFuzzyCompare(m_spanKHz, kHz));
        a->setActionGroup(spanGroup);
        connect(a, &QAction::triggered, this, [this, kHz]() {
            applySpanKHz(kHz, /*persistAndEmit=*/true);
        });
    };
    addSpan(tr("±2 kHz"),  MiniPanSettings::kSpanTightKHz);     // 4 kHz span
    addSpan(tr("±5 kHz"),  MiniPanSettings::kSpanNarrowKHz);   // 10 kHz span
    addSpan(tr("±10 kHz"), MiniPanSettings::kSpanWideKHz);     // 20 kHz span

    QMenu* brightnessMenu = menu.addMenu(tr("Signal Brightness"));
    auto* brightnessGroup = new QActionGroup(brightnessMenu);
    brightnessGroup->setExclusive(true);
    const auto addBrightness = [&](const QString& text, double gain) {
        QAction* action = brightnessMenu->addAction(text);
        action->setCheckable(true);
        action->setChecked(qFuzzyCompare(m_signalBrightness, gain));
        action->setActionGroup(brightnessGroup);
        connect(action, &QAction::triggered, this, [this, gain]() {
            applySignalBrightness(gain, /*persist=*/true);
        });
    };
    addBrightness(tr("Normal (Off)"), MiniPanSettings::kBrightnessNormal);
    addBrightness(tr("Bright"), MiniPanSettings::kBrightnessBright);
    addBrightness(tr("Brighter"), MiniPanSettings::kBrightnessBrighter);
    addBrightness(tr("Maximum"), MiniPanSettings::kBrightnessMaximum);
    menu.exec(e->globalPos());
}

// ── Feed lifecycle ────────────────────────────────────────────────────────────
// show/hide is the one hook that catches every way this applet can come and go:
// the tray toggle, the container's close button, a float, a dock, and the
// panel-wide layout apply. MainWindow starts consuming pan frames on true and
// stops on false — nothing radio-side is created or destroyed either way.

void MiniPanApplet::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    emit feedWanted(true);
}

void MiniPanApplet::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    emit feedWanted(false);
}

} // namespace AetherSDR
