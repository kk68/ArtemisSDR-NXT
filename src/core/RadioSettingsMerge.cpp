// =================================================================
// src/core/RadioSettingsMerge.cpp  (AetherSunSDR)
// =================================================================
// See RadioSettingsMerge.h.
// =================================================================

#include "RadioSettingsMerge.h"

#include "AppSettings.h"

#include <QHash>
#include <QJsonValue>

#include <algorithm>

namespace AetherSDR {

namespace {

bool namedObjectArray(const QJsonArray& array)
{
    if (array.isEmpty()) {
        return false;
    }
    for (const QJsonValue& value : array) {
        if (!value.isObject()
            || !value.toObject().value(QStringLiteral("name")).isString()) {
            return false;
        }
    }
    return true;
}

} // namespace

QJsonArray RadioSettingsMerge::mergeArrays(const QJsonArray& base, const QJsonArray& over)
{
    if (!namedObjectArray(base) || !namedObjectArray(over)) {
        return over;
    }
    QJsonArray out;
    QHash<QString, qsizetype> index;
    for (const QJsonValue& value : base) {
        index.insert(value.toObject().value(QStringLiteral("name")).toString(), out.size());
        out.append(value);
    }
    for (const QJsonValue& value : over) {
        const QString name = value.toObject().value(QStringLiteral("name")).toString();
        if (const auto it = index.constFind(name); it != index.cend()) {
            out[it.value()] = mergeDocuments(out[it.value()].toObject(), value.toObject());
        } else {
            index.insert(name, out.size());
            out.append(value);
        }
    }
    return out;
}

QJsonObject RadioSettingsMerge::mergeDocuments(const QJsonObject& base, const QJsonObject& over)
{
    QJsonObject out = base;
    for (auto it = over.begin(); it != over.end(); ++it) {
        const QJsonValue mine = out.value(it.key());
        if (mine.isObject() && it.value().isObject()) {
            out.insert(it.key(), mergeDocuments(mine.toObject(), it.value().toObject()));
        } else if (mine.isArray() && it.value().isArray()) {
            out.insert(it.key(), mergeArrays(mine.toArray(), it.value().toArray()));
        } else {
            out.insert(it.key(), it.value());
        }
    }
    return out;
}

QStringList RadioSettingsMerge::legacyEndpointIds(const QString& family, const QString& address)
{
    if (address.isEmpty()) {
        return {};
    }
    // ConnectionPanel::prepareAnanEndpoint before the identity probe.
    if (family == QLatin1String("anan") || family == QLatin1String("anang2")) {
        return {QStringLiteral("%1-ip:%2").arg(family, address)};
    }
    // ConnectionPanel::prepareSunSdrEndpoint before the identity probe.
    if (family == QLatin1String("sunsdr2dx")) {
        return {QStringLiteral("sunsdr-bridge:%1").arg(address)};
    }
    return {};
}

RadioSettingsMerge::Result RadioSettingsMerge::absorb(const RadioSettingsScope& canonical,
                                                      const RadioSettingsScope& alias)
{
    Result result;
    if (!canonical.isValid() || !alias.isValid()
        || canonical.family() != alias.family()
        || canonical.radioId().isEmpty() || alias.radioId().isEmpty()
        || canonical.radioId() == alias.radioId()) {
        return result;
    }
    const QStringList names =
        AppSettings::instance().radioFeatureNames(alias.family(), alias.radioId());
    for (const QString& name : names) {
        int aliasVersion = 0;
        const QJsonObject aliasDoc = alias.featureExact(name, &aliasVersion);
        int canonicalVersion = 0;
        const QJsonObject canonicalDoc = canonical.featureExact(name, &canonicalVersion);
        const bool both = canonicalVersion > 0;
        const QJsonObject merged = both ? mergeDocuments(canonicalDoc, aliasDoc) : aliasDoc;
        const int version = std::max(aliasVersion, canonicalVersion);
        if (!canonical.setFeature(name, version, merged) || !alias.removeFeature(name)) {
            result.failed.append(name);
            continue;
        }
        if (both) {
            ++result.merged;
        } else {
            ++result.copied;
        }
    }
    return result;
}

} // namespace AetherSDR
