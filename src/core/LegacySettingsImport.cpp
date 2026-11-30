#include "LegacySettingsImport.h"

#include "AppIdentity.h"
#include "SettingsPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QtGlobal>

namespace AetherSDR::LegacySettingsImport {
namespace {

constexpr char kMarkerName[] = ".imported-from-aethersunsdr";

// Recursively copy a file or directory. Never overwrites an existing target.
bool copyEntry(const QString& src, const QString& dst)
{
    const QFileInfo info(src);
    if (info.isSymLink())
        return true;                       // don't follow links out of the tree
    if (info.isDir()) {
        if (!QDir().mkpath(dst))
            return false;
        const QDir dir(src);
        bool ok = true;
        const auto entries = dir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries
                                           | QDir::Hidden | QDir::System);
        for (const QString& name : entries) {
            ok = copyEntry(src + QLatin1Char('/') + name, dst + QLatin1Char('/') + name) && ok;
        }
        return ok;
    }
    if (QFileInfo::exists(dst))
        return true;                       // keep whatever is already there
    QDir().mkpath(QFileInfo(dst).absolutePath());
    return QFile::copy(src, dst);
}

void writeMarker(const QString& newRoot, const Result& result)
{
    QDir().mkpath(newRoot);
    QSaveFile marker(newRoot + QLatin1Char('/') + QLatin1String(kMarkerName));
    if (!marker.open(QIODevice::WriteOnly | QIODevice::Text))
        return;
    QByteArray body = "Settings imported from AetherSunSDR on "
                      + QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toUtf8()
                      + "\n";
    for (const QString& entry : result.copied)
        body += "copied: " + entry.toUtf8() + "\n";
    for (const QString& entry : result.failed)
        body += "failed: " + entry.toUtf8() + "\n";
    marker.write(body);
    marker.commit();
}

} // namespace

bool isExcludedEntry(const QString& name)
{
    // Not settings: caches, downloads, logs, runtimes, scratch. The nested
    // "AetherSDR" folder is the AppConfig/AppLocalData location of the old
    // org/app name, which holds only caches and downloaded packs.
    static const QSet<QString> kExcludedDirs = {
        QStringLiteral("cache"),         QStringLiteral("logs"),
        QStringLiteral("models"),        QStringLiteral("dsp-runtimes"),
        QStringLiteral("nvidia-afx"),    QStringLiteral("tts-qwen-runtime"),
        QStringLiteral("spothub"),       QStringLiteral("settings-quarantine"),
        QStringLiteral("Recordings"),    QString::fromLatin1(AppIdentity::kLegacyDataDirName),
        QString::fromLatin1(kMarkerName),
    };
    if (kExcludedDirs.contains(name))
        return true;
    const QString lower = name.toLower();
    return lower.endsWith(QLatin1String(".log")) || lower.endsWith(QLatin1String(".dmp"))
        || lower.endsWith(QLatin1String(".tmp")) || lower.endsWith(QLatin1String(".lock"));
}

Result importRoots(const QList<QPair<QString, QString>>& roots,
                   const QString& newDatabasePath)
{
    Result result;
    if (roots.isEmpty()) {
        result.skipReason = QStringLiteral("no roots");
        return result;
    }
    const QString primaryNewRoot = roots.first().second;
    if (QFileInfo::exists(primaryNewRoot + QLatin1Char('/') + QLatin1String(kMarkerName))) {
        result.skipReason = QStringLiteral("already imported");
        return result;
    }
    if (QFileInfo::exists(newDatabasePath)) {
        result.skipReason = QStringLiteral("settings database already exists");
        return result;
    }

    bool anyLegacy = false;
    QSet<QString> seenLegacyRoots;
    for (const auto& [legacyRoot, newRoot] : roots) {
        const QString canonical = QDir(legacyRoot).absolutePath();
        if (seenLegacyRoots.contains(canonical) || !QDir(legacyRoot).exists())
            continue;
        seenLegacyRoots.insert(canonical);
        anyLegacy = true;

        const QDir legacy(legacyRoot);
        const auto entries = legacy.entryList(QDir::NoDotAndDotDot | QDir::AllEntries
                                              | QDir::Hidden | QDir::System);
        for (const QString& name : entries) {
            if (isExcludedEntry(name))
                continue;
            const QString src = legacyRoot + QLatin1Char('/') + name;
            const QString dst = newRoot + QLatin1Char('/') + name;
            if (copyEntry(src, dst))
                result.copied << QDir::toNativeSeparators(src);
            else
                result.failed << QDir::toNativeSeparators(src);
        }
    }
    if (!anyLegacy) {
        result.skipReason = QStringLiteral("no AetherSunSDR settings found");
        return result;
    }

    result.ran = true;
    result.imported = !result.copied.isEmpty();
    writeMarker(primaryNewRoot, result);
    return result;
}

Result runOnce()
{
    if (!qEnvironmentVariable("AETHER_SETTINGS_DIR").isEmpty()) {
        Result skipped;
        skipped.skipReason = QStringLiteral("AETHER_SETTINGS_DIR override");
        return skipped;
    }

    const QString legacyName = QString::fromLatin1(AppIdentity::kLegacyDataDirName);
    const QString newName = AppIdentity::dataDirName();
    QList<QPair<QString, QString>> roots;
    // Primary root first: it holds the settings database and the marker.
    for (const auto location : {QStandardPaths::GenericConfigLocation,
                                QStandardPaths::GenericDataLocation}) {
        const QString base = QStandardPaths::writableLocation(location);
        if (base.isEmpty())
            continue;
        roots.append({base + QLatin1Char('/') + legacyName, base + QLatin1Char('/') + newName});
    }
    return importRoots(roots, SettingsPaths::databasePath());
}

} // namespace AetherSDR::LegacySettingsImport
