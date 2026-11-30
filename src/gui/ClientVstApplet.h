#pragma once

#include <QWidget>

class QPushButton;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;
class PooDooLogo;
class VstEntryListView;
namespace vst { class VstChain; }

// Docked tile for one hosted VST chain — ClientPuduApplet-shaped:
//
//   ┌──────────── AetherRack™ ────────────┐
//   │  [Enable] [BYP]              (WET)  │
//   │  ● PluginName              VST3     │
//   │  ● OtherPlugin             VST2·32  │
//   │                            [Edit…]  │
//   └─────────────────────────────────────┘
//
// The list is a compact painted view of the chain's entries: LED + name
// + format badge per row, click to select, right-click for the same
// Bypass / Open editor / Remove menu the rack offers.  Edit… raises the
// StripVstPanel for this side (MainWindow owns that hand-off).
class ClientVstApplet : public QWidget {
    Q_OBJECT

public:
    enum class Side { Tx, Rx };

    explicit ClientVstApplet(Side side = Side::Tx, QWidget* parent = nullptr);

    void setAudioEngine(AudioEngine* engine);
    // Direct binding for tests and for callers that hold a chain without
    // an engine.  setAudioEngine() routes through this.
    void setChain(vst::VstChain* chain);
    void refreshEnableFromEngine();
    Side side() const { return m_side; }

    bool isEnableChecked() const;
    bool isBypassChecked() const;
    int  entryRowCount() const;

signals:
    void editRequested();

private:
    void buildUI();
    void syncControlsFromEngine();
    void persist();

    AudioEngine*      m_audio{nullptr};
    const Side        m_side{Side::Tx};
    vst::VstChain*    m_chain{nullptr};
    PooDooLogo*       m_logo{nullptr};
    QPushButton*      m_enable{nullptr};
    QPushButton*      m_bypass{nullptr};
    QPushButton*      m_edit{nullptr};
    ClientCompKnob*   m_wet{nullptr};
    VstEntryListView* m_list{nullptr};
    bool              m_restoring{false};
};

} // namespace AetherSDR
