#include "DspRuntimePack.h"
#include "AppDataRoot.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrent>

namespace AetherSDR {

namespace {
constexpr int kTransferTimeoutMs = 30000; // Bound stalled runtime downloads.
QString packName(DspRuntimePack::Kind kind)
{
    return kind == DspRuntimePack::Nr4 ? QStringLiteral("nr4") : QStringLiteral("dfnr");
}

QString runtimesRoot()
{
    // Fixed folder, not AppLocalDataLocation: see AppDataRoot.h.
    return QDir(appDataRoot()).filePath(QStringLiteral("dsp-runtimes"));
}
}

DspRuntimePack::DspRuntimePack(Kind kind, QObject* parent)
    : QObject(parent), m_kind(kind), m_nam(new QNetworkAccessManager(this))
{
    m_nam->setTransferTimeout(kTransferTimeoutMs);
    m_installedAtStartup = isInstalled();
}

DspRuntimePack::~DspRuntimePack() { cancel(); }

QString DspRuntimePack::cacheRoot() const
{
    return QDir(runtimesRoot()).filePath(packName(m_kind));
}

QString DspRuntimePack::installDirectory() const
{
    return QDir(cacheRoot()).filePath(QStringLiteral("current"));
}

QString DspRuntimePack::requiredFile() const
{
#ifdef Q_OS_WIN
    return m_kind == Nr4 ? QStringLiteral("libfftw3f-3.dll")
                         : QStringLiteral("deepfilter.dll");
#else
    return {};
#endif
}

bool DspRuntimePack::isInstalled() const
{
    return QFileInfo::exists(QDir(installDirectory()).filePath(requiredFile()))
           && QFileInfo::exists(QDir(installDirectory()).filePath(QStringLiteral("receipt.json")));
}

QString DspRuntimePack::statusText() const
{
    if (!isInstalled())
        return tr("Not installed");
    // Installed this session: the DLL search path is set at startup, so the
    // selector stays off until a restart. Say so instead of "ready".
    return m_installedAtStartup ? tr("Installed — ready")
                                : tr("Installed — restart ArtemisSDR-NXT to activate");
}

QString DspRuntimePack::archiveUrl() const
{
    if (m_kind == Nr4)
        return QStringLiteral("https://fftw.org/pub/fftw/fftw-3.3.5-dll64.zip");
    return QStringLiteral("https://github.com/ten9876/AetherSDR/releases/download/dfnr-libs/libdeepfilter-windows-x86_64.tar.gz");
}

QByteArray DspRuntimePack::archiveSha256() const
{
    return m_kind == Nr4
        ? QByteArrayLiteral("cfd88dc0e8d7001115ea79e069a2c695d52c8947f5b4f3b7ac54a192756f439f")
        : QByteArrayLiteral("61541e9bb215c163d19baf91d63c24bc013850b3a502fcf7d2956595e012195a");
}

void DspRuntimePack::prepareRuntimeSearchPath()
{
    // Packs that earlier builds installed into the nested org/app folder move
    // to the fixed one first, so downloader, loader and DLL search agree.
    migrateLegacyAppDataDir(QStringLiteral("dsp-runtimes/nr4"));
    migrateLegacyAppDataDir(QStringLiteral("dsp-runtimes/dfnr"));
    migrateLegacyAppDataDir(QStringLiteral("nvidia-afx"));
#ifdef Q_OS_WIN
    QStringList dirs;
    for (Kind kind : {Nr4, Dfnr}) {
        DspRuntimePack pack(kind);
        if (pack.isInstalled())
            dirs << QDir::toNativeSeparators(pack.installDirectory());
    }
    if (dirs.isEmpty()) return;
    const QByteArray oldPath = qgetenv("PATH");
    QByteArray prefix = dirs.join(QLatin1Char(';')).toLocal8Bit();
    if (!oldPath.isEmpty()) prefix += ';' + oldPath;
    qputenv("PATH", prefix);
#endif
}

void DspRuntimePack::cancel()
{
    m_cancelled = true;
    if (m_reply) m_reply->abort();
    if (m_file) { m_file->close(); delete m_file; m_file = nullptr; }
}

void DspRuntimePack::fail(const QString& message)
{
    if (m_file) { m_file->close(); delete m_file; m_file = nullptr; }
    if (!m_archivePath.isEmpty()) QFile::remove(m_archivePath);
    if (!m_stagingPath.isEmpty()) QDir(m_stagingPath).removeRecursively();
    m_busy = false;
    emit finished(false, message);
}

void DspRuntimePack::install()
{
#ifndef Q_OS_WIN
    emit finished(false, tr("In-app NR4/DFNR runtime installation is currently available on Windows."));
    return;
#else
    if (m_busy) return;
    m_busy = true;
    m_cancelled = false;
    m_hash.reset();
    QDir().mkpath(cacheRoot());
    m_archivePath = QDir(cacheRoot()).filePath(QStringLiteral("download.part"));
    m_stagingPath = QDir(cacheRoot()).filePath(QStringLiteral(".staging"));
    QFile::remove(m_archivePath);
    QDir(m_stagingPath).removeRecursively();
    QDir().mkpath(m_stagingPath);

    m_file = new QFile(m_archivePath);
    if (!m_file->open(QIODevice::WriteOnly)) {
        fail(tr("Cannot write the DSP runtime cache."));
        return;
    }
    QNetworkRequest request{QUrl(archiveUrl())};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_nam->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        const QByteArray bytes = m_reply->readAll();
        if (m_file->write(bytes) != bytes.size()) {
            m_reply->abort();
            return;
        }
        m_hash.addData(bytes);
    });
    connect(m_reply, &QNetworkReply::downloadProgress, this,
            [this](qint64 received, qint64 total) {
        emit progress(total > 0 ? int(received * 100 / total) : -1, received, total);
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        const auto error = m_reply->error();
        const QString errorText = m_reply->errorString();
        m_reply->deleteLater();
        m_reply = nullptr;
        m_file->flush(); m_file->close(); delete m_file; m_file = nullptr;
        if (m_cancelled) { fail(tr("Download cancelled.")); return; }
        if (error != QNetworkReply::NoError) { fail(tr("Download failed: %1").arg(errorText)); return; }
        if (m_hash.result().toHex() != archiveSha256()) {
            fail(tr("Checksum mismatch. The downloaded runtime was not installed."));
            return;
        }
        auto* watcher = new QFutureWatcher<QString>(this);
        connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
            const QString error = watcher->result();
            watcher->deleteLater();
            QFile::remove(m_archivePath);
            if (!error.isEmpty()) { fail(error); return; }
            const QString current = installDirectory();
            QDir(current).removeRecursively();
            if (!QDir().rename(m_stagingPath, current)) {
                fail(tr("Could not commit the DSP runtime installation."));
                return;
            }
            m_stagingPath.clear();
            QJsonObject receipt{{QStringLiteral("component"), packName(m_kind)},
                                {QStringLiteral("url"), archiveUrl()},
                                {QStringLiteral("sha256"), QString::fromLatin1(archiveSha256())}};
            QSaveFile f(QDir(current).filePath(QStringLiteral("receipt.json")));
            if (f.open(QIODevice::WriteOnly)) {
                f.write(QJsonDocument(receipt).toJson(QJsonDocument::Indented));
                f.commit();
            }
            m_busy = false;
            emit finished(true, tr("Installed — restart ArtemisSDR-NXT to activate."));
        });
        watcher->setFuture(QtConcurrent::run(&DspRuntimePack::extractAndValidate,
                                              m_archivePath, m_stagingPath, m_kind));
    });
#endif
}

QString DspRuntimePack::extractAndValidate(const QString& archive, const QString& staging,
                                           Kind kind)
{
    QProcess tar;
    tar.start(QStringLiteral("tar"), {QStringLiteral("-xf"), archive,
                                      QStringLiteral("-C"), staging});
    if (!tar.waitForFinished(600000) || tar.exitCode() != 0)
        return tr("Runtime extraction failed: %1")
            .arg(QString::fromLocal8Bit(tar.readAllStandardError()).trimmed());

    const QString wanted = kind == Nr4 ? QStringLiteral("libfftw3f-3.dll")
                                       : QStringLiteral("deepfilter.dll");
    QDirIterator it(staging, {wanted}, QDir::Files, QDirIterator::Subdirectories);
    if (!it.hasNext()) return tr("Downloaded archive did not contain %1.").arg(wanted);
    const QString source = it.next();
    const QString target = QDir(staging).filePath(wanted);
    if (QFileInfo(source).absoluteFilePath() != QFileInfo(target).absoluteFilePath()) {
        QFile::remove(target);
        if (!QFile::copy(source, target)) return tr("Could not stage %1.").arg(wanted);
    }
    return {};
}

} // namespace AetherSDR
