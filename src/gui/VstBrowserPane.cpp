#include "VstBrowserPane.h"
#include "Theme.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "core/vst/BridgeRuntime.h"
#include "core/vst/VstPluginScanner.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMetaObject>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr const char* kSeparator = ";";

// Compact input styling shared by the folder and search boxes.
constexpr const char* kEditStyle =
    "QLineEdit { background: {{color.background.1}}; color: {{color.text.primary}};"
    " border: 1px solid {{color.border.strong}}; border-radius: 3px;"
    " padding: 2px 6px; font-size: 11px; }";

constexpr const char* kListStyle =
    "QListWidget { background: {{color.background.0}}; color: {{color.text.primary}};"
    " border: 1px solid {{color.border.strong}}; border-radius: 3px; font-size: 11px; }"
    "QListWidget::item { padding: 2px 4px; }"
    "QListWidget::item:selected { background: {{color.accent.dim}};"
    " color: {{color.text.primary}}; }";

constexpr const char* kButtonStyle =
    "QPushButton { background: {{color.background.1}}; color: {{color.text.primary}};"
    " border: 1px solid {{color.border.strong}}; border-radius: 3px;"
    " padding: 2px 10px; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:disabled { background: {{color.button.background.disabled}};"
    " color: {{color.button.foreground.disabled}};"
    " border: 1px solid {{color.button.border.disabled}}; }";

constexpr const char* kStatusStyle =
    "QLabel { color: {{color.text.label}}; font-size: 10px; background: transparent; }";

QString badgeFor(const vst::PluginInfo& info)
{
    QString b = info.format == vst::Format::Vst2 ? QStringLiteral("VST2")
                                                 : QStringLiteral("VST3");
    if (info.bitness == vst::Bitness::X86) b += QString::fromUtf8("\xc2\xb7" "32");
    return b;
}

} // namespace

QStringList VstBrowserPane::scanFolders()
{
    const QString stored = AppSettings::instance()
        .value(QLatin1String(kFoldersKey), QString()).toString();
    if (!stored.isEmpty()) {
        QStringList out;
        for (const QString& f : stored.split(QLatin1String(kSeparator), Qt::SkipEmptyParts)) {
            const QString t = f.trimmed();
            if (!t.isEmpty()) out << t;
        }
        return out;
    }
    QStringList roots = vst::VstPluginScanner::defaultRoots();
    // A common operator-managed folder on this shack's machines; only
    // offered when it actually exists so the default list never lists a
    // path that scans to nothing.
    const QString shack = QStringLiteral("C:\\VST PLUGINS");
    if (QFileInfo::exists(shack) && !roots.contains(shack, Qt::CaseInsensitive)) roots << shack;
    return roots;
}

void VstBrowserPane::setScanFolders(const QStringList& folders)
{
    QStringList clean;
    for (const QString& f : folders) {
        const QString t = f.trimmed();
        if (!t.isEmpty() && !clean.contains(t, Qt::CaseInsensitive)) clean << t;
    }
    auto& s = AppSettings::instance();
    s.setValue(QLatin1String(kFoldersKey), clean.join(QLatin1String(kSeparator)));
    s.save();
}

VstBrowserPane::VstBrowserPane(QWidget* parent) : QWidget(parent)
{
    setAccessibleName(QStringLiteral("VST plug-in browser"));
    buildUi();
}

VstBrowserPane::~VstBrowserPane()
{
    // The worker posts its result back to this object; wait for it here
    // so nothing lands on a half-destroyed widget.
    if (m_scanThread) {
        m_scanThread->wait();
    }
}

void VstBrowserPane::buildUi()
{
    auto& tm = ThemeManager::instance();
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // Folder row.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        auto* lbl = new QLabel(QStringLiteral("Folders"));
        tm.applyStyleSheet(lbl, kStatusStyle);
        row->addWidget(lbl);

        m_folderEdit = new QLineEdit;
        m_folderEdit->setAccessibleName(QStringLiteral("Plug-in scan folders"));
        m_folderEdit->setToolTip(QStringLiteral("Folders to scan, separated by ';'"));
        m_folderEdit->setText(scanFolders().join(QLatin1String(kSeparator)));
        tm.applyStyleSheet(m_folderEdit, kEditStyle);
        connect(m_folderEdit, &QLineEdit::editingFinished, this, &VstBrowserPane::applyFolderEdit);
        row->addWidget(m_folderEdit, 1);

        m_browse = new QPushButton(QStringLiteral("Browse\xe2\x80\xa6"));
        m_browse->setAccessibleName(QStringLiteral("Add a plug-in folder"));
        tm.applyStyleSheet(m_browse, kButtonStyle);
        connect(m_browse, &QPushButton::clicked, this, &VstBrowserPane::browseForFolder);
        row->addWidget(m_browse);

        m_rescan = new QPushButton(QStringLiteral("Rescan"));
        m_rescan->setAccessibleName(QStringLiteral("Rescan plug-in folders"));
        tm.applyStyleSheet(m_rescan, kButtonStyle);
        connect(m_rescan, &QPushButton::clicked, this, [this]() {
            applyFolderEdit();
            rescan();
        });
        row->addWidget(m_rescan);
        root->addLayout(row);
    }

    // Search + chips.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_search = new QLineEdit;
        m_search->setPlaceholderText(QStringLiteral("Search plug-ins"));
        m_search->setAccessibleName(QStringLiteral("Search plug-ins"));
        m_search->setClearButtonEnabled(true);
        tm.applyStyleSheet(m_search, kEditStyle);
        connect(m_search, &QLineEdit::textChanged, this, &VstBrowserPane::refilter);
        row->addWidget(m_search, 1);

        auto makeChip = [this, &row](const QString& text, const QString& a11y) {
            auto* chip = new QPushButton(text);
            chip->setCheckable(true);
            chip->setChecked(true);
            chip->setFixedHeight(22);
            chip->setAccessibleName(a11y);
            applyToggleButtonStyle(chip, ToggleTribe::Accent);
            connect(chip, &QPushButton::toggled, this, &VstBrowserPane::refilter);
            row->addWidget(chip);
            return chip;
        };
        m_chipVst3 = makeChip(QStringLiteral("VST3"),   QStringLiteral("Show VST3 plug-ins"));
        m_chipVst2 = makeChip(QStringLiteral("VST2"),   QStringLiteral("Show VST2 plug-ins"));
        m_chip32   = makeChip(QStringLiteral("32-bit"), QStringLiteral("Show 32-bit plug-ins"));
        root->addLayout(row);
    }

    m_list = new QListWidget;
    m_list->setAccessibleName(QStringLiteral("Scanned plug-ins"));
    m_list->setAlternatingRowColors(false);
    m_list->setMinimumHeight(110);
    tm.applyStyleSheet(m_list, kListStyle);
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        chooseCurrent();
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_add->setEnabled(m_hostingAvailable && row >= 0);
    });
    root->addWidget(m_list, 1);

    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_status = new QLabel;
        tm.applyStyleSheet(m_status, kStatusStyle);
        row->addWidget(m_status, 1);
        m_add = new QPushButton(QStringLiteral("Add"));
        m_add->setAccessibleName(QStringLiteral("Add selected plug-in to the rack"));
        m_add->setEnabled(false);
        tm.applyStyleSheet(m_add, kButtonStyle);
        connect(m_add, &QPushButton::clicked, this, &VstBrowserPane::chooseCurrent);
        row->addWidget(m_add);
        root->addLayout(row);
    }
}

void VstBrowserPane::setHostingAvailable(bool available)
{
    m_hostingAvailable = available;
    m_add->setEnabled(available && m_list->currentRow() >= 0);
    m_add->setToolTip(available ? QString()
                                : QStringLiteral("VST hosting is not built in this binary"));
}

void VstBrowserPane::browseForFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Choose a plug-in folder"));
    if (dir.isEmpty()) return;
    QStringList folders = scanFolders();
    const QString native = QDir::toNativeSeparators(dir);
    if (!folders.contains(native, Qt::CaseInsensitive)) folders << native;
    setScanFolders(folders);
    m_folderEdit->setText(folders.join(QLatin1String(kSeparator)));
    rescan();
}

void VstBrowserPane::applyFolderEdit()
{
    const QStringList typed = m_folderEdit->text().split(QLatin1String(kSeparator), Qt::SkipEmptyParts);
    setScanFolders(typed);
    m_folderEdit->setText(scanFolders().join(QLatin1String(kSeparator)));
}

void VstBrowserPane::rescan()
{
    m_folderEdit->setText(scanFolders().join(QLatin1String(kSeparator)));
    startScan(scanFolders());
}

void VstBrowserPane::startScan(const QStringList& roots)
{
    const int gen = ++m_generation;
    m_status->setText(QStringLiteral("Scanning\xe2\x80\xa6"));
    m_rescan->setEnabled(false);

    QPointer<VstBrowserPane> self(this);
    // QThread::create runs the scan off the GUI thread; the result is
    // posted back as a queued call, which the event loop drops if this
    // pane is gone by then (the destructor waits on the thread first).
    // The describer opens every VST3 module so shell modules (WaveShell)
    // list the plug-ins they carry; the cache keeps repeat scans instant.
    const vst::ModuleDescriber describer = vst::bridgeModuleDescriber();
    const QString cacheFile = vst::scanCachePath();
    QThread* worker = QThread::create([self, roots, gen, describer, cacheFile]() {
        const QList<vst::PluginInfo> found = vst::VstPluginScanner::scan(roots, describer, cacheFile);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, gen, found]() {
            if (self) self->onScanFinished(gen, found);
        }, Qt::QueuedConnection);
    });
    worker->setObjectName(QStringLiteral("vst-scan"));
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    m_scanThread = worker;
    worker->start();
}

void VstBrowserPane::onScanFinished(int generation, const QList<vst::PluginInfo>& found)
{
    if (generation != m_generation) return;   // superseded by a newer scan
    m_results = found;
    m_rescan->setEnabled(true);
    refilter();
}

void VstBrowserPane::refilter()
{
    const QString needle = m_search->text().trimmed();
    const bool showVst3 = m_chipVst3->isChecked();
    const bool showVst2 = m_chipVst2->isChecked();
    const bool show32   = m_chip32->isChecked();

    m_list->clear();
    int shown = 0;
    for (int i = 0; i < m_results.size(); ++i) {
        const auto& info = m_results[i];
        if (info.format == vst::Format::Vst3 && !showVst3) continue;
        if (info.format == vst::Format::Vst2 && !showVst2) continue;
        if (info.bitness == vst::Bitness::X86 && !show32) continue;
        if (!needle.isEmpty() && !info.name.contains(needle, Qt::CaseInsensitive)
            && !info.vendor.contains(needle, Qt::CaseInsensitive)
            && !info.path.contains(needle, Qt::CaseInsensitive)) continue;
        // "NS1 Stereo (Waves)   —   VST3": vendor in brackets when the module
        // reported one, REAPER style, so a shell's plug-ins read like REAPER's list.
        const QString label = info.vendor.isEmpty()
            ? info.name
            : QStringLiteral("%1 (%2)").arg(info.name, info.vendor);
        auto* item = new QListWidgetItem(
            QStringLiteral("%1   \xe2\x80\x94   %2").arg(label, badgeFor(info)));
        // A class out of a shell module is told apart by the module file,
        // so the tooltip carries the whole path rather than just the folder.
        item->setToolTip(info.classUid.isEmpty()
            ? QDir::toNativeSeparators(QFileInfo(info.path).absolutePath())
            : QDir::toNativeSeparators(info.path));
        item->setData(Qt::UserRole, i);
        m_list->addItem(item);
        ++shown;
    }
    m_status->setText(m_results.isEmpty()
        ? QStringLiteral("No plug-ins found")
        : QStringLiteral("%1 of %2 plug-ins").arg(shown).arg(m_results.size()));
    m_add->setEnabled(m_hostingAvailable && m_list->currentRow() >= 0);
}

void VstBrowserPane::chooseCurrent()
{
    if (!m_hostingAvailable) return;
    auto* item = m_list->currentItem();
    if (!item) return;
    const int idx = item->data(Qt::UserRole).toInt();
    if (idx < 0 || idx >= m_results.size()) return;
    emit pluginChosen(m_results[idx]);
}

} // namespace AetherSDR
