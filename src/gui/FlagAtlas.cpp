#include "FlagAtlas.h"

#include "core/CountryFlags.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

#include <utility>

namespace AetherSDR {

namespace {
Q_LOGGING_CATEGORY(lcFlags, "aether.flags")
}

FlagAtlas& FlagAtlas::instance()
{
    static FlagAtlas atlas;
    return atlas;
}

FlagAtlas::FlagAtlas()
{
    load();
}

void FlagAtlas::load()
{
    QPixmap px(QStringLiteral(":/flags/atlas.png"));
    if (px.isNull()) {
        qCWarning(lcFlags) << "flag atlas image missing; spot chips will have no flags";
        return;
    }

    QFile jf(QStringLiteral(":/flags/atlas.json"));
    if (!jf.open(QIODevice::ReadOnly)) {
        qCWarning(lcFlags) << "flag atlas metadata missing; spot chips will have no flags";
        return;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jf.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcFlags) << "flag atlas metadata unreadable:" << err.errorString();
        return;
    }
    const QJsonObject sprites = doc.object().value(QStringLiteral("sprites")).toObject();
    QHash<QString, QRect> rects;
    rects.reserve(sprites.size());
    for (auto it = sprites.constBegin(); it != sprites.constEnd(); ++it) {
        const QJsonObject s = it.value().toObject();
        const QRect r(s.value(QStringLiteral("x")).toInt(),
                      s.value(QStringLiteral("y")).toInt(),
                      s.value(QStringLiteral("width")).toInt(),
                      s.value(QStringLiteral("height")).toInt());
        if (r.width() <= 0 || r.height() <= 0) continue;
        if (!QRect(QPoint(0, 0), px.size()).contains(r)) continue;
        const QString key = CountryFlags::normaliseFlagCode(it.key());
        if (key.isEmpty()) continue;
        rects.insert(key, r);
    }
    if (rects.isEmpty()) {
        qCWarning(lcFlags) << "flag atlas metadata has no usable sprites";
        return;
    }
    m_pixmap = std::move(px);
    m_rects = std::move(rects);
    qCDebug(lcFlags) << "flag atlas loaded:" << m_rects.size() << "flags";
}

bool FlagAtlas::sourceRect(const QString& flagCode, QRect* out) const
{
    if (!isReady()) return false;
    const QString key = CountryFlags::normaliseFlagCode(flagCode);
    if (key.isEmpty()) return false;
    const auto it = m_rects.constFind(key);
    if (it == m_rects.constEnd()) return false;
    if (out) *out = it.value();
    return true;
}

QPixmap FlagAtlas::flagPixmap(const QString& flagCode) const
{
    QRect r;
    if (!sourceRect(flagCode, &r)) return {};
    return m_pixmap.copy(r);
}

} // namespace AetherSDR
