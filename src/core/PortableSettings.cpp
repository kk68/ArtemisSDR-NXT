#include "core/PortableSettings.h"

#include "core/AppSettings.h"
#include "core/SettingsDatabase.h"
#include "core/SettingsPaths.h"
#include "core/ZipArchive.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTemporaryDir>

namespace AetherSDR {
namespace {

constexpr int kPackageSchema = 1;
const QString kDatabaseEntry = QStringLiteral("settings/AetherSDR.db");
const QString kManifestEntry = QStringLiteral("manifest.json");

bool isPortableAsset(const QString& relative)
{
    return relative == QLatin1String("ChannelStrip.settings")
        || relative == QLatin1String("midi.settings")
        || (relative.startsWith(QLatin1String("midi/"))
            && relative.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive))
        || (relative.startsWith(QLatin1String("themes/"))
            && relative.endsWith(QLatin1String(".json"), Qt::CaseInsensitive));
}

void collectAssets(const QDir& root, const QString& relativeDir,
                   QList<ZipEntryData>& entries, QJsonArray& assetNames)
{
    const QDir dir(root.filePath(relativeDir));
    if (!dir.exists()) {
        return;
    }
    const QFileInfoList children = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& child : children) {
        const QString relative = relativeDir.isEmpty()
            ? child.fileName() : relativeDir + QLatin1Char('/') + child.fileName();
        if (child.isDir()) {
            collectAssets(root, relative, entries, assetNames);
            continue;
        }
        if (!isPortableAsset(relative)) {
            continue;
        }
        QFile file(child.absoluteFilePath());
        if (file.open(QIODevice::ReadOnly)) {
            entries.append({QStringLiteral("assets/") + relative, file.readAll()});
            assetNames.append(relative);
        }
    }
}

bool writeAtomically(const QString& path, const QByteArray& data, QString* error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not create %1").arg(QFileInfo(path).absolutePath());
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()
        || !file.commit()) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not write %1: %2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool readAndValidatePackage(const QString& path, QMap<QString, QByteArray>& entries,
                            QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not read %1: %2").arg(path, file.errorString());
        }
        return false;
    }
    ZipReadLimits limits;
    limits.maxEntries = 512;
    limits.maxEntryUncompressedBytes = 128ULL * 1024ULL * 1024ULL;
    limits.maxTotalUncompressedBytes = 192ULL * 1024ULL * 1024ULL;
    entries = readZipEntries(file.readAll(), error, limits);
    if (!entries.contains(kManifestEntry) || !entries.contains(kDatabaseEntry)) {
        if (error != nullptr) {
            *error = QStringLiteral("This is not a complete ArtemisSDR-NXT settings backup.");
        }
        return false;
    }
    const QJsonDocument manifest = QJsonDocument::fromJson(entries.value(kManifestEntry));
    if (!manifest.isObject()
        || manifest.object().value(QStringLiteral("format")).toString()
               != QLatin1String("AetherSDR portable settings")
        || manifest.object().value(QStringLiteral("schema")).toInt() != kPackageSchema) {
        if (error != nullptr) {
            *error = QStringLiteral("Unsupported or invalid settings-backup manifest.");
        }
        return false;
    }
    QTemporaryDir temporary;
    if (!temporary.isValid()) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not create a temporary verification directory.");
        }
        return false;
    }
    const QString database = temporary.filePath(QStringLiteral("AetherSDR.db"));
    if (!writeAtomically(database, entries.value(kDatabaseEntry), error)
        || !SettingsDatabase::verifyBackupFile(database)) {
        if (error != nullptr && error->isEmpty()) {
            *error = QStringLiteral("The settings database in this backup is damaged.");
        }
        return false;
    }
    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        if (it.key() == kManifestEntry || it.key() == kDatabaseEntry) {
            continue;
        }
        if (!it.key().startsWith(QLatin1String("assets/"))
            || !isPortableAsset(it.key().mid(7))) {
            if (error != nullptr) {
                *error = QStringLiteral("Backup contains an unexpected entry: %1").arg(it.key());
            }
            return false;
        }
    }
    return true;
}

} // namespace

QString PortableSettings::pendingPath()
{
    return SettingsPaths::configDir() + QStringLiteral("/pending-settings-import.aetherbackup");
}

bool PortableSettings::exportPackage(const QString& path, QString* error)
{
    QTemporaryDir temporary;
    if (!temporary.isValid()) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not create a temporary export directory.");
        }
        return false;
    }
    const QString snapshot = temporary.filePath(QStringLiteral("AetherSDR.db"));
    if (!AppSettings::instance().exportSnapshot(snapshot, error)) {
        return false;
    }
    QFile database(snapshot);
    if (!database.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not read the verified settings snapshot.");
        }
        return false;
    }

    QList<ZipEntryData> entries;
    entries.append({kDatabaseEntry, database.readAll()});
    QJsonArray assets;
    const QDir config(SettingsPaths::configDir());
    for (const QString& root : {QStringLiteral("ChannelStrip.settings"),
                                QStringLiteral("midi.settings"),
                                QStringLiteral("midi"), QStringLiteral("themes")}) {
        const QFileInfo info(config.filePath(root));
        if (info.isDir()) {
            collectAssets(config, root, entries, assets);
        } else if (info.isFile() && isPortableAsset(root)) {
            QFile asset(info.absoluteFilePath());
            if (asset.open(QIODevice::ReadOnly)) {
                entries.append({QStringLiteral("assets/") + root, asset.readAll()});
                assets.append(root);
            }
        }
    }
    QJsonObject manifest{
        {QStringLiteral("format"), QStringLiteral("AetherSDR portable settings")},
        {QStringLiteral("schema"), kPackageSchema},
        {QStringLiteral("createdUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("applicationVersion"), QCoreApplication::applicationVersion()},
        {QStringLiteral("credentialsIncluded"), false},
        {QStringLiteral("assets"), assets}};
    entries.prepend({kManifestEntry, QJsonDocument(manifest).toJson(QJsonDocument::Compact)});
    const QByteArray archive = writeDeflatedZip(entries);
    if (archive.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("Could not create the settings archive.");
        }
        return false;
    }
    return writeAtomically(path, archive, error);
}

bool PortableSettings::stageImport(const QString& path, QString* error)
{
    QMap<QString, QByteArray> entries;
    if (!readAndValidatePackage(path, entries, error)) {
        return false;
    }
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = source.errorString();
        }
        return false;
    }
    return writeAtomically(pendingPath(), source.readAll(), error);
}

PortableSettings::ApplyResult PortableSettings::applyPendingImport()
{
    ApplyResult result;
    const QString pending = pendingPath();
    if (!QFile::exists(pending)) {
        return result;
    }
    result.found = true;
    QMap<QString, QByteArray> entries;
    if (!readAndValidatePackage(pending, entries, &result.message)) {
        QFile::rename(pending, pending + QStringLiteral(".invalid"));
        return result;
    }

    const QString configDir = SettingsPaths::configDir();
    QDir().mkpath(configDir);
    const QString databasePath = SettingsPaths::databasePath();
    if (QFile::exists(databasePath)) {
        const QString backup = SettingsPaths::backupsDir()
            + QStringLiteral("/AetherSDR-")
            + QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"))
            + QStringLiteral("-preimport.db");
        QDir().mkpath(SettingsPaths::backupsDir());
        QFile::copy(databasePath, backup);
    }
    QString writeError;
    if (!writeAtomically(databasePath, entries.value(kDatabaseEntry), &writeError)) {
        result.message = writeError;
        return result;
    }
    QFile::remove(databasePath + QStringLiteral("-wal"));
    QFile::remove(databasePath + QStringLiteral("-shm"));

    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("assets/"))) {
            continue;
        }
        const QString relative = it.key().mid(7);
        if (!writeAtomically(QDir(configDir).filePath(relative), it.value(), &writeError)) {
            result.message = writeError;
            return result;
        }
    }
    QFile::remove(pending);
    result.applied = true;
    result.message = QStringLiteral(
        "Portable ArtemisSDR-NXT settings were restored. Passwords remain in the OS keychain and were not imported.");
    return result;
}

} // namespace AetherSDR
