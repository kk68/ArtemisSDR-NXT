#pragma once
// Where hosted plug-in state and the bridge log live.
//
// QStandardPaths::AppLocalDataLocation is <LOCALAPPDATA>/<org>/<app>, and
// the organisation name is set after the audio engine (and so the chains)
// exist, so during start-up that location changes from
// <LOCALAPPDATA>/AetherSDR to <LOCALAPPDATA>/AetherSDR/AetherSDR: a plug-in
// loaded early looked for its state in one folder and its state was saved
// into the other at shutdown, and every setting was gone on the next start
// (KK68, 2026-09-18). Anchor on the generic data location instead, which
// does not depend on either name, and on the folder the settings database
// already uses.
#include <QDir>
#include <QStandardPaths>
#include <QString>

namespace AetherSDR::vst {

inline QString dataRoot()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath();
    }
    return base + QStringLiteral("/ArtemisSDR-NXT");
}

} // namespace AetherSDR::vst
