#pragma once

#include <QWidget>

class QLabel;
class QPushButton;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;
class PooDooLogo;
class VstBrowserPane;
class VstRackWidget;
namespace vst { class VstChain; }

// Floating / embeddable editor for one hosted VST chain — the
// "AetherRack" panel.  Same construction kit as StripPuduPanel: frameless
// title bar, PooDooLogo wordmark, ClientCompKnob rotary, persisted
// geometry under "StripVstPanelGeometry".
//
//   ┌─ Aetherial TX VST Rack ─────────────────────────── — □ ✕ ┐
//   │                     AetherRack™                          │
//   │  [ON] [BYP]   (WET)   latency 2.7 ms · 128 samples       │
//   │  [IN] ─▶ ┃ plug-in ┃ ─▶ ┃ plug-in ┃ ─▶ [OUT]              │
//   │  [+ ADD] [EDIT] [REMOVE]                                 │
//   │  ┌ browser pane (slides in under the rack on ADD) ┐      │
//   └──────────────────────────────────────────────────────────┘
//
// No IN / OUT meters: VstChain has no metering tap and the engine's
// only post-chain peak (the TX final limiter) sits after every other
// stage too, so a meter there would not describe this rack.  The row
// shows the summed latency instead.
//
// Without a bridge in the binary (vst::bridgeAvailable() false) the
// panel says so and disables ADD; everything else stays inspectable.
class StripVstPanel : public QWidget {
    Q_OBJECT

public:
    enum class Side { Tx, Rx };

    explicit StripVstPanel(AudioEngine* engine, QWidget* parent = nullptr);
    ~StripVstPanel() override;

    void showForTx();
    void showForRx();
    Side side() const { return m_side; }

    // Pull masters + latency from the bound chain.
    void syncControlsFromEngine();

    VstRackWidget* rack() const { return m_rack; }

signals:
    void bypassToggled(Side side, bool bypassed);

protected:
    void closeEvent(QCloseEvent* ev) override;
    void moveEvent(QMoveEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void saveGeometryToSettings();
    void restoreGeometryFromSettings();
    void bindChain(vst::VstChain* chain);
    vst::VstChain* chain() const;
    void persist();
    void updateLatency();
    void updateSelectionButtons(int index);
    void showFor(Side side, const QString& title);

    AudioEngine*    m_audio{nullptr};
    Side            m_side{Side::Tx};
    vst::VstChain*  m_chain{nullptr};
    QWidget*        m_titleBar{nullptr};   // EditorFramelessTitleBar*
    PooDooLogo*     m_logo{nullptr};
    QPushButton*    m_on{nullptr};
    QPushButton*    m_bypass{nullptr};
    ClientCompKnob* m_wet{nullptr};
    QLabel*         m_latency{nullptr};
    QLabel*         m_notice{nullptr};
    VstRackWidget*  m_rack{nullptr};
    QPushButton*    m_add{nullptr};
    QPushButton*    m_edit{nullptr};
    QPushButton*    m_remove{nullptr};
    VstBrowserPane* m_browser{nullptr};
    bool            m_restoring{false};
    bool            m_browserScanned{false};
};

} // namespace AetherSDR
