#pragma once

#include <QString>
#include <QStringList>

namespace AetherSDR::LegacySettingsImport {

struct Result {
    bool ran{false};          // an import was attempted on this launch
    bool imported{false};     // at least one entry was copied
    QStringList copied;       // entries copied (relative to each legacy root)
    QStringList failed;       // entries that could not be copied
    QString skipReason;       // why nothing ran, when ran == false
};

// One-time import of the operator's settings from the AetherSunSDR build
// (which stores them under the upstream "AetherSDR" folder name) into the
// ArtemisSDR-NXT folders.
//
// Copies settings only: the settings database and its backups, themes, MIDI
// profiles, channel-strip presets, memories, and VST rack state. Caches,
// downloads (models, DSP packs, NVIDIA AFX), logs, crash dumps and the TTS
// runtime are not copied. Never overwrites, moves or deletes anything; the
// AetherSunSDR folders are only read.
//
// Runs only when the new settings database does not exist yet and the import
// marker is absent, and never when AETHER_SETTINGS_DIR redirects the store
// (tests, --config against an isolated store). Call after
// QCoreApplication's application/organization names are set and before
// anything opens the settings store.
Result runOnce();

// Same import with explicit roots, for tests. Each pair is
// {legacyRoot, newRoot}; newDatabasePath decides whether it already ran.
Result importRoots(const QList<QPair<QString, QString>>& roots,
                   const QString& newDatabasePath);

// Top-level names under a legacy root that are not settings.
bool isExcludedEntry(const QString& name);

} // namespace AetherSDR::LegacySettingsImport
