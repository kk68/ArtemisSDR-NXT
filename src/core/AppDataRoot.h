#pragma once
// One fixed per-user data folder for downloaded runtimes (NR4, DFNR, BNR).
//
// QStandardPaths::AppLocalDataLocation is <LOCALAPPDATA>/<org>/<app> and
// depends on when it is asked: before main() sets the organisation name it
// is <LOCALAPPDATA>/ArtemisSDR-NXT, after it <LOCALAPPDATA>/ArtemisSDR-NXT/
// ArtemisSDR-NXT. The downloader and the loader asked at different moments,
// so a pack was installed into one folder and looked for in the other, and
// NR4 / BNR asked to be downloaded again after every restart (KK68,
// 2026-12-01). Same cause and same cure as vst/VstPaths.h: anchor on the
// generic data location, which depends on neither name.
#include <QDir>
#include <QStandardPaths>
#include <QString>

namespace AetherSDR {

inline QString appDataRoot()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty())
        base = QDir::tempPath();
    return base + QStringLiteral("/ArtemisSDR-NXT");
}

// Where earlier builds may have put a pack: the nested org/app folder.
inline QString legacyNestedAppDataRoot()
{
    return appDataRoot() + QStringLiteral("/ArtemisSDR-NXT");
}

// Move <legacy>/<sub> to <root>/<sub> when only the legacy copy exists.
// Called once at startup, before anything loads a runtime.
inline void migrateLegacyAppDataDir(const QString& sub)
{
    const QString target = QDir(appDataRoot()).filePath(sub);
    const QString legacy = QDir(legacyNestedAppDataRoot()).filePath(sub);
    const QString targetCurrent = QDir(target).filePath(QStringLiteral("current"));
    const QString legacyCurrent = QDir(legacy).filePath(QStringLiteral("current"));
    if (QDir(targetCurrent).exists() || !QDir(legacyCurrent).exists())
        return;
    QDir().mkpath(target);
    QDir().rename(legacyCurrent, targetCurrent);
}

} // namespace AetherSDR
