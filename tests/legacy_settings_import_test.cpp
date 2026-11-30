// LegacySettingsImport: the one-time ArtemisSDR-NXT import of the operator's
// AetherSunSDR settings. Works only on temporary directories.

#include "core/LegacySettingsImport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_failures;
}

void writeFile(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write(data);
}

QByteArray readFile(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

using namespace AetherSDR::LegacySettingsImport;

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    check(tmp.isValid(), "temporary directory");
    const QString legacy = tmp.filePath(QStringLiteral("AetherSDR"));
    const QString fresh = tmp.filePath(QStringLiteral("ArtemisSDR-NXT"));
    const QString newDb = fresh + QStringLiteral("/AetherSDR.db");

    // Settings that must come across.
    writeFile(legacy + "/AetherSDR.db", "settings-db");
    writeFile(legacy + "/AetherSDR.db-wal", "wal");
    writeFile(legacy + "/settings-backups/AetherSDR-20261116-auto.db", "backup");
    writeFile(legacy + "/vst-state/tx/plugin.vststate", "vst");
    writeFile(legacy + "/vst-scan-cache.json", "{}");
    writeFile(legacy + "/themes/mine.aethertheme", "theme");
    writeFile(legacy + "/midi.settings", "midi");
    // Not settings: must stay behind.
    writeFile(legacy + "/cache/osm-tiles/1.png", "tile");
    writeFile(legacy + "/logs/aethersdr.log", "log");
    writeFile(legacy + "/models/big.onnx", "model");
    writeFile(legacy + "/dsp-runtimes/nr4/x.dll", "dll");
    writeFile(legacy + "/nvidia-afx/current/components.json", "afx");
    writeFile(legacy + "/tts-qwen-runtime/python.exe", "py");
    writeFile(legacy + "/spothub/dxcluster.log", "spots");
    writeFile(legacy + "/AetherSDR/cache/x", "nested app-data cache");
    writeFile(legacy + "/crash-1.dmp", "dump");

    const Result first = importRoots({{legacy, fresh}}, newDb);
    check(first.ran && first.imported, "first launch imports");
    check(first.failed.isEmpty(), "nothing failed");
    check(readFile(newDb) == "settings-db", "settings database copied");
    check(QFileInfo::exists(fresh + "/AetherSDR.db-wal"), "database WAL copied");
    check(QFileInfo::exists(fresh + "/settings-backups/AetherSDR-20261116-auto.db"),
          "settings backups copied");
    check(QFileInfo::exists(fresh + "/vst-state/tx/plugin.vststate"), "VST state copied");
    check(QFileInfo::exists(fresh + "/vst-scan-cache.json"), "VST scan cache copied");
    check(QFileInfo::exists(fresh + "/themes/mine.aethertheme"), "themes copied");
    check(QFileInfo::exists(fresh + "/midi.settings"), "MIDI settings copied");
    for (const char* skipped : {"/cache", "/logs", "/models", "/dsp-runtimes", "/nvidia-afx",
                                "/tts-qwen-runtime", "/spothub", "/AetherSDR", "/crash-1.dmp"}) {
        check(!QFileInfo::exists(fresh + QLatin1String(skipped)),
              (std::string("not copied: ") + skipped).c_str());
    }
    check(QFileInfo::exists(fresh + "/.imported-from-aethersunsdr"), "marker written");
    check(readFile(legacy + "/AetherSDR.db") == "settings-db"
              && QFileInfo::exists(legacy + "/cache/osm-tiles/1.png"),
          "legacy folder left untouched");

    // Second launch: never runs again, never overwrites newer settings.
    writeFile(newDb, "changed-in-nxt");
    writeFile(legacy + "/AetherSDR.db", "changed-in-aethersunsdr");
    const Result second = importRoots({{legacy, fresh}}, newDb);
    check(!second.ran, "second launch does not import again");
    check(readFile(newDb) == "changed-in-nxt", "ArtemisSDR-NXT settings not overwritten");

    // A fresh profile with an existing database (no marker) is left alone.
    const QString other = tmp.filePath(QStringLiteral("other"));
    writeFile(other + "/AetherSDR.db", "own");
    const Result existing = importRoots({{legacy, other}}, other + "/AetherSDR.db");
    check(!existing.ran && readFile(other + "/AetherSDR.db") == "own",
          "existing ArtemisSDR-NXT database is never replaced");

    // No AetherSunSDR install: nothing happens, no marker.
    const QString empty = tmp.filePath(QStringLiteral("empty"));
    const Result none = importRoots({{tmp.filePath("missing"), empty}}, empty + "/AetherSDR.db");
    check(!none.ran && !QFileInfo::exists(empty + "/.imported-from-aethersunsdr"),
          "no legacy settings: no import, no marker");

    std::printf("%s\n", g_failures == 0 ? "ALL PASSED" : "FAILURES");
    return g_failures == 0 ? 0 : 1;
}
