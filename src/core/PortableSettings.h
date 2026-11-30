#pragma once

#include <QString>

namespace AetherSDR {

// Portable operator settings package. Credentials remain in the platform
// keychain; caches, downloaded models and FFTW wisdom are machine-specific and
// deliberately excluded.
class PortableSettings final {
public:
    static bool exportPackage(const QString& path, QString* error = nullptr);
    static bool stageImport(const QString& path, QString* error = nullptr);

    struct ApplyResult {
        bool found = false;
        bool applied = false;
        QString message;
    };
    // Called before AppSettings::load() on the next process start.
    static ApplyResult applyPendingImport();

private:
    static QString pendingPath();
};

} // namespace AetherSDR
