#include "core/vst/VstPluginScanner.h"

#include "core/vst/VstLog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>

#include <algorithm>

namespace AetherSDR::vst {

namespace {

bool isVst3Name(const QString& name)
{
    return name.endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive);
}

bool isDllName(const QString& name)
{
    return name.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive);
}

void addCandidate(const QString& path, Format format, QSet<QString>& seen, QList<PluginInfo>& out)
{
    const QString key = QDir::cleanPath(path).toLower();
    if (seen.contains(key)) {
        return;
    }
    seen.insert(key);
    PluginInfo info;
    info.path    = QDir::toNativeSeparators(QDir::cleanPath(path));
    info.format  = format;
    info.name    = QFileInfo(path).completeBaseName();
    info.bitness = VstPluginScanner::probeBitness(path);
    out.append(info);
}

// Mirrors Artemis: list this directory's plug-in files, then — while the
// depth budget lasts — descend into each subdirectory. A bundle directory
// is a leaf. `depth` counts remaining directory levels to enter.
void collect(const QDir& dir, int depth, QSet<QString>& seen, QList<PluginInfo>& out)
{
    const QFileInfoList files = dir.entryInfoList(
        QDir::Files | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name);
    for (const QFileInfo& file : files) {
        const QString name = file.fileName();
        if (isVst3Name(name)) {
            addCandidate(file.absoluteFilePath(), Format::Vst3, seen, out);
        } else if (isDllName(name)) {
            addCandidate(file.absoluteFilePath(), Format::Vst2, seen, out);
        }
    }

    if (depth <= 0) {
        return;
    }

    const QFileInfoList subdirs = dir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name);
    for (const QFileInfo& sub : subdirs) {
        if (isVst3Name(sub.fileName())) {
            addCandidate(sub.absoluteFilePath(), Format::Vst3, seen, out);
            continue;
        }
        collect(QDir(sub.absoluteFilePath()), depth - 1, seen, out);
    }
}

Bitness machineToBitness(quint16 machine)
{
    // IMAGE_FILE_MACHINE_I386 / IMAGE_FILE_MACHINE_AMD64.
    switch (machine) {
    case 0x014c: return Bitness::X86;
    case 0x8664: return Bitness::X64;
    default:     return Bitness::Unknown;
    }
}

Bitness probeFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return Bitness::Unknown;
    }
    // DOS header: "MZ" then e_lfanew (offset of the PE signature) at 0x3C.
    const QByteArray dos = file.read(0x40);
    if (dos.size() < 0x40 || dos[0] != 'M' || dos[1] != 'Z') {
        return Bitness::Unknown;
    }
    const quint32 peOffset = qFromLittleEndian<quint32>(dos.constData() + 0x3C);
    if (!file.seek(peOffset)) {
        return Bitness::Unknown;
    }
    // "PE\0\0" followed by IMAGE_FILE_HEADER, whose first field is Machine.
    const QByteArray pe = file.read(6);
    if (pe.size() < 6 || pe[0] != 'P' || pe[1] != 'E' || pe[2] != '\0' || pe[3] != '\0') {
        return Bitness::Unknown;
    }
    return machineToBitness(qFromLittleEndian<quint16>(pe.constData() + 4));
}

bool bundleHasArch(const QString& bundlePath, const QString& archDir)
{
    const QDir dir(bundlePath + QStringLiteral("/Contents/") + archDir);
    if (!dir.exists()) {
        return false;
    }
    return !dir.entryList(QStringList{QStringLiteral("*.vst3")}, QDir::Files).isEmpty();
}

// ---------------------------------------------------------------------
// Describe cache: {"version":1,"modules":{"<lower path>":{"size":..,
// "mtime":..,"classes":[{"uid","name","category","vendor"},...]}}}
// ---------------------------------------------------------------------

struct CachedModule {
    qint64                 size{-1};
    qint64                 mtime{-1};
    QList<ModuleClassInfo> classes;
};

using DescribeCache = QHash<QString, CachedModule>;

QString cacheKey(const QString& path)
{
    return QDir::cleanPath(path).toLower();
}

// Size + mtime of what the describer would open. A bundle directory's own
// mtime rarely changes when its binary is replaced, so the inner binary is
// stamped instead when there is one.
void stampModule(const QString& path, qint64* size, qint64* mtime)
{
    QFileInfo info(path);
    if (info.isDir()) {
        for (const QString& arch : {QStringLiteral("x86_64-win"), QStringLiteral("x86-win")}) {
            const QDir dir(path + QStringLiteral("/Contents/") + arch);
            const QFileInfoList inner = dir.entryInfoList(QStringList{QStringLiteral("*.vst3")}, QDir::Files);
            if (!inner.isEmpty()) {
                info = inner.first();
                break;
            }
        }
    }
    *size  = info.exists() ? info.size() : -1;
    *mtime = info.exists() ? info.lastModified().toMSecsSinceEpoch() : -1;
}

DescribeCache loadCache(const QString& file)
{
    DescribeCache cache;
    if (file.isEmpty()) {
        return cache;
    }
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        return cache;
    }
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    if (root.value(QStringLiteral("version")).toInt() != 1) {
        return cache;
    }
    const QJsonObject modules = root.value(QStringLiteral("modules")).toObject();
    for (auto it = modules.constBegin(); it != modules.constEnd(); ++it) {
        const QJsonObject m = it.value().toObject();
        CachedModule entry;
        entry.size  = static_cast<qint64>(m.value(QStringLiteral("size")).toDouble(-1));
        entry.mtime = static_cast<qint64>(m.value(QStringLiteral("mtime")).toDouble(-1));
        const QJsonArray classes = m.value(QStringLiteral("classes")).toArray();
        for (const QJsonValue& v : classes) {
            const QJsonObject c = v.toObject();
            ModuleClassInfo ci;
            ci.uid      = c.value(QStringLiteral("uid")).toString();
            ci.name     = c.value(QStringLiteral("name")).toString();
            ci.category = c.value(QStringLiteral("category")).toString();
            ci.vendor   = c.value(QStringLiteral("vendor")).toString();
            if (!ci.uid.isEmpty()) {
                entry.classes.append(ci);
            }
        }
        cache.insert(it.key(), entry);
    }
    return cache;
}

void saveCache(const QString& file, const DescribeCache& cache)
{
    if (file.isEmpty()) {
        return;
    }
    QJsonObject modules;
    for (auto it = cache.constBegin(); it != cache.constEnd(); ++it) {
        QJsonArray classes;
        for (const ModuleClassInfo& ci : it.value().classes) {
            QJsonObject c;
            c[QStringLiteral("uid")]      = ci.uid;
            c[QStringLiteral("name")]     = ci.name;
            c[QStringLiteral("category")] = ci.category;
            c[QStringLiteral("vendor")]   = ci.vendor;
            classes.append(c);
        }
        QJsonObject m;
        m[QStringLiteral("size")]    = static_cast<double>(it.value().size);
        m[QStringLiteral("mtime")]   = static_cast<double>(it.value().mtime);
        m[QStringLiteral("classes")] = classes;
        modules.insert(it.key(), m);
    }
    QJsonObject root;
    root[QStringLiteral("version")] = 1;
    root[QStringLiteral("modules")] = modules;

    QDir().mkpath(QFileInfo(file).absolutePath());
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly)) {
        qCWarning(lcVst) << "scan cache not writable:" << file;
        return;
    }
    out.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    out.commit();
}

// Replace each VST3 row by the classes its module exports; keep the row
// as-is when the module yields nothing. `cache` is consulted first and
// ends up holding exactly the modules seen in this scan.
QList<PluginInfo> expandModules(const QList<PluginInfo>& rows,
                                const ModuleDescriber& describer,
                                DescribeCache& cache)
{
    DescribeCache seen;
    QList<PluginInfo> out;
    out.reserve(rows.size());
    for (const PluginInfo& row : rows) {
        if (row.format != Format::Vst3) {
            out.append(row);
            continue;
        }
        qint64 size = -1;
        qint64 mtime = -1;
        stampModule(row.path, &size, &mtime);
        const QString key = cacheKey(row.path);
        CachedModule entry;
        const auto hit = cache.constFind(key);
        if (hit != cache.constEnd() && hit->size == size && hit->mtime == mtime) {
            entry = *hit;
        } else {
            entry.size    = size;
            entry.mtime   = mtime;
            entry.classes = describer(row.path);
            qCInfo(lcVst) << "described" << row.path << "classes=" << entry.classes.size();
        }
        seen.insert(key, entry);

        if (entry.classes.isEmpty()) {
            out.append(row);
            continue;
        }
        for (const ModuleClassInfo& ci : entry.classes) {
            PluginInfo info = row;
            info.classUid = ci.uid;
            info.vendor   = ci.vendor;
            if (!ci.name.trimmed().isEmpty()) {
                info.name = ci.name.trimmed();
            }
            out.append(info);
        }
    }
    cache = std::move(seen);
    return out;
}

} // namespace

QList<PluginInfo> VstPluginScanner::scan(const QStringList& roots,
                                         const ModuleDescriber& describer,
                                         const QString& cacheFile)
{
    QList<PluginInfo> found;
    QSet<QString> seen;
    for (const QString& root : roots) {
        if (root.trimmed().isEmpty()) {
            continue;
        }
        const QDir dir(root);
        if (!dir.exists()) {
            continue;
        }
        collect(dir, kMaxDepth, seen, found);
    }
    if (describer) {
        DescribeCache cache = loadCache(cacheFile);
        found = expandModules(found, describer, cache);
        saveCache(cacheFile, cache);
    }
    std::ranges::stable_sort(found, [](const PluginInfo& a, const PluginInfo& b) {
        const int byName = a.name.compare(b.name, Qt::CaseInsensitive);
        return byName != 0 ? byName < 0 : a.path.compare(b.path, Qt::CaseInsensitive) < 0;
    });
    return found;
}

QStringList VstPluginScanner::defaultRoots()
{
    return {
        QStringLiteral("C:/Program Files/Common Files/VST3"),
        QStringLiteral("C:/Program Files/VSTPlugIns"),
        QStringLiteral("C:/Program Files/Steinberg/VstPlugins"),
    };
}

Bitness VstPluginScanner::probeBitness(const QString& path)
{
    const QFileInfo info(path);
    if (info.isDir()) {
        // A bundle may ship both; prefer the host's own architecture.
        if (bundleHasArch(path, QStringLiteral("x86_64-win"))) {
            return Bitness::X64;
        }
        if (bundleHasArch(path, QStringLiteral("x86-win"))) {
            return Bitness::X86;
        }
        return Bitness::Unknown;
    }
    if (!info.isFile()) {
        return Bitness::Unknown;
    }
    return probeFile(path);
}

} // namespace AetherSDR::vst
