#include "gui/SendAssistSettings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>

namespace AetherSDR {
namespace SendAssistSettings {

namespace {

QJsonObject readObject()
{
    return QJsonDocument::fromJson(
               AppSettings::instance().value(rootKey()).toString().toUtf8())
        .object();
}

} // namespace

QVariant value(const QString& field, const QVariant& defaultValue)
{
    const QJsonValue v = readObject().value(field);
    return v.isUndefined() ? defaultValue : QVariant(v.toString());
}

void setValue(const QString& field, const QVariant& val)
{
    QJsonObject obj = readObject();
    obj.insert(field, val.toString());
    auto& s = AppSettings::instance();
    s.setValue(rootKey(), QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

} // namespace SendAssistSettings
} // namespace AetherSDR
