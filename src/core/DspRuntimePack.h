#pragma once

#include <QObject>
#include <QCryptographicHash>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace AetherSDR {

// Download-on-demand manager for the small native runtimes used by NR4 and
// DFNR. Archives are checksum pinned and committed to the per-user cache only
// after extraction and payload validation succeeds.
class DspRuntimePack final : public QObject {
    Q_OBJECT
public:
    enum Kind { Nr4, Dfnr };

    explicit DspRuntimePack(Kind kind, QObject* parent = nullptr);
    ~DspRuntimePack() override;

    Kind kind() const { return m_kind; }
    bool busy() const { return m_busy; }
    bool isInstalled() const;
    bool wasInstalledAtStartup() const { return m_installedAtStartup; }
    QString statusText() const;
    QString installDirectory() const;

    static void prepareRuntimeSearchPath();

public slots:
    void install();
    void cancel();

signals:
    void progress(int percent, qint64 received, qint64 total);
    void finished(bool ok, const QString& message);

private:
    QString cacheRoot() const;
    QString archiveUrl() const;
    QByteArray archiveSha256() const;
    QString requiredFile() const;
    void fail(const QString& message);
    static QString extractAndValidate(const QString& archive, const QString& staging,
                                      Kind kind);

    Kind m_kind;
    bool m_busy{false};
    bool m_installedAtStartup{false};
    bool m_cancelled{false};
    QNetworkAccessManager* m_nam{nullptr};
    QNetworkReply* m_reply{nullptr};
    QFile* m_file{nullptr};
    QString m_archivePath;
    QString m_stagingPath;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
};

} // namespace AetherSDR
