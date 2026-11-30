#pragma once

#include "core/vst/VstTypes.h"

#include <QList>
#include <QPointer>
#include <QStringList>
#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QThread;

namespace AetherSDR {

// The ADD PLUGINS pane: a folder row (editable ';'-joined list, Browse…,
// Rescan), a search box, three filter chips (VST3 / VST2 / 32-bit) and
// the scan results.  Double-clicking a result or pressing Add emits
// pluginChosen() with the scanner's PluginInfo; the owner adds it to
// whichever chain it is editing, so one pane serves both scopes.
//
// Scanning walks the plug-in folders on a worker QThread so a slow
// network share never freezes the GUI; a rescan started while one is
// running supersedes it (results are tagged with a generation number).
//
// Folders are app-wide in AppSettings under "VstScanFolders" — the
// RadioSetupDialog's "Plug-in folders" group writes the same key
// through scanFolders() / setScanFolders().
class VstBrowserPane : public QWidget {
    Q_OBJECT

public:
    static constexpr const char* kFoldersKey = "VstScanFolders";

    explicit VstBrowserPane(QWidget* parent = nullptr);
    ~VstBrowserPane() override;

    // Persisted folder list; defaults to VstPluginScanner::defaultRoots()
    // plus "C:\VST PLUGINS" when that directory exists.
    static QStringList scanFolders();
    static void        setScanFolders(const QStringList& folders);

    // Greys out Add when the binary has no bridge — the list still shows
    // what a VST-enabled build would offer.
    void setHostingAvailable(bool available);

    // Re-read the folders from settings and scan.  Called by the owner
    // when the pane becomes visible.
    void rescan();

    bool isScanning() const { return m_scanThread != nullptr; }
    int  resultCount() const { return m_results.size(); }

signals:
    void pluginChosen(const AetherSDR::vst::PluginInfo& info);

private:
    void buildUi();
    void browseForFolder();
    void applyFolderEdit();
    void startScan(const QStringList& roots);
    void onScanFinished(int generation, const QList<vst::PluginInfo>& found);
    void refilter();
    void chooseCurrent();

    QLineEdit*   m_folderEdit{nullptr};
    QPushButton* m_browse{nullptr};
    QPushButton* m_rescan{nullptr};
    QLineEdit*   m_search{nullptr};
    QPushButton* m_chipVst3{nullptr};
    QPushButton* m_chipVst2{nullptr};
    QPushButton* m_chip32{nullptr};
    QListWidget* m_list{nullptr};
    QPushButton* m_add{nullptr};
    QLabel*      m_status{nullptr};

    QList<vst::PluginInfo> m_results;
    QPointer<QThread>      m_scanThread;
    int                    m_generation{0};
    bool                   m_hostingAvailable{true};
};

} // namespace AetherSDR
