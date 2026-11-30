// RadioSettingsMerge: one radio, one settings scope.
//
// Invariants under test:
//  - document merge: the alias wins a plain conflict, objects recurse so
//    per-band maps union, arrays of {name} objects union by name, other
//    arrays are replaced, keys only the canonical side has survive
//  - absorb(): a feature only the alias has is copied, a feature both have
//    is merged with the schema version kept at the newer of the two, the
//    alias rows are gone afterwards, canonical-only rows are untouched,
//    and a second absorb is a no-op
//  - guards: same scope, different family, family-wide row: nothing moves
//  - legacyEndpointIds() names exactly the synthetic identities the
//    connection panel used to hand out
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsMerge.h"
#include "core/RadioSettingsScope.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>

#include <iostream>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* label)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << label << '\n';
    if (!condition) {
        ++g_failures;
    }
}

QJsonObject profile(const char* name, int mic, int high)
{
    return QJsonObject{{QStringLiteral("name"), QString::fromLatin1(name)},
                       {QStringLiteral("micLevel"), mic},
                       {QStringLiteral("filterHighHz"), high}};
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile_(QStringLiteral("radio-settings-merge-test"));
    QCoreApplication app(argc, argv);
    auto& settings = AppSettings::instance();
    settings.load();

    // ── Pure merge ──────────────────────────────────────────────────────────
    {
        const QJsonObject base{
            {QStringLiteral("mode"), QStringLiteral("LSB")},
            {QStringLiteral("onlyBase"), 1},
            {QStringLiteral("ext"), QJsonObject{
                {QStringLiteral("diversity"), QJsonObject{
                    {QStringLiteral("enabled"), false},
                    {QStringLiteral("byBand"), QJsonObject{
                        {QStringLiteral("20m"), QJsonObject{{QStringLiteral("gainDb"), 6.0}}},
                        {QStringLiteral("40m"), QJsonObject{{QStringLiteral("gainDb"), 6.0}}}}}}}}},
            {QStringLiteral("samples"), QJsonArray{1, 2, 3}},
            {QStringLiteral("profiles"), QJsonArray{profile("Rag Chew", 50, 2900),
                                                    profile("AM-9K", 50, 4500)}}};
        const QJsonObject over{
            {QStringLiteral("mode"), QStringLiteral("USB")},
            {QStringLiteral("onlyOver"), 2},
            {QStringLiteral("ext"), QJsonObject{
                {QStringLiteral("diversity"), QJsonObject{
                    {QStringLiteral("enabled"), true},
                    {QStringLiteral("byBand"), QJsonObject{
                        {QStringLiteral("40m"), QJsonObject{{QStringLiteral("gainDb"), 17.5}}}}}}}}},
            {QStringLiteral("samples"), QJsonArray{9}},
            {QStringLiteral("profiles"), QJsonArray{profile("Rag Chew", 71, 3020),
                                                    profile("ESSB-4K", 71, 4020)}}};
        const QJsonObject merged = RadioSettingsMerge::mergeDocuments(base, over);
        check(merged.value(QStringLiteral("mode")).toString() == QLatin1String("USB"),
              "merge: the alias wins a plain conflict");
        check(merged.value(QStringLiteral("onlyBase")).toInt() == 1
                  && merged.value(QStringLiteral("onlyOver")).toInt() == 2,
              "merge: keys from either side survive");
        const QJsonObject byBand = merged.value(QStringLiteral("ext")).toObject()
            .value(QStringLiteral("diversity")).toObject().value(QStringLiteral("byBand")).toObject();
        check(byBand.size() == 2
                  && byBand.value(QStringLiteral("40m")).toObject().value(QStringLiteral("gainDb")).toDouble() == 17.5
                  && byBand.value(QStringLiteral("20m")).toObject().value(QStringLiteral("gainDb")).toDouble() == 6.0,
              "merge: per-band maps union, the alias band replaces the same band");
        check(merged.value(QStringLiteral("ext")).toObject().value(QStringLiteral("diversity"))
                  .toObject().value(QStringLiteral("enabled")).toBool(),
              "merge: nested scalars follow the alias");
        check(merged.value(QStringLiteral("samples")).toArray() == QJsonArray{9},
              "merge: an unnamed array is replaced, not concatenated");
        const QJsonArray profiles = merged.value(QStringLiteral("profiles")).toArray();
        check(profiles.size() == 3
                  && profiles.at(0).toObject().value(QStringLiteral("name")).toString() == QLatin1String("Rag Chew")
                  && profiles.at(0).toObject().value(QStringLiteral("micLevel")).toInt() == 71
                  && profiles.at(1).toObject().value(QStringLiteral("name")).toString() == QLatin1String("AM-9K")
                  && profiles.at(2).toObject().value(QStringLiteral("name")).toString() == QLatin1String("ESSB-4K"),
              "merge: named profiles union by name, the alias version of a shared name wins");
    }

    // ── Legacy identities ───────────────────────────────────────────────────
    check(RadioSettingsMerge::legacyEndpointIds(QStringLiteral("anan"), QStringLiteral("10.0.3.34"))
              == QStringList{QStringLiteral("anan-ip:10.0.3.34")},
          "legacy ids: the ANAN manual endpoint");
    check(RadioSettingsMerge::legacyEndpointIds(QStringLiteral("anang2"), QStringLiteral("10.0.3.34"))
              == QStringList{QStringLiteral("anang2-ip:10.0.3.34")},
          "legacy ids: the ANAN-G2 manual endpoint");
    check(RadioSettingsMerge::legacyEndpointIds(QStringLiteral("sunsdr2dx"), QStringLiteral("10.0.3.50"))
              == QStringList{QStringLiteral("sunsdr-bridge:10.0.3.50")},
          "legacy ids: the SunSDR bridge endpoint");
    check(RadioSettingsMerge::legacyEndpointIds(QStringLiteral("hl2"), QStringLiteral("10.0.3.9")).isEmpty()
              && RadioSettingsMerge::legacyEndpointIds(QStringLiteral("anan"), QString()).isEmpty(),
          "legacy ids: none for families that always resolved, none without an address");

    // ── absorb() against the store ──────────────────────────────────────────
    {
        const RadioSettingsScope canonical(QStringLiteral("anan"), QStringLiteral("68:27:19:96:A5:48"));
        const RadioSettingsScope alias(QStringLiteral("anan"), QStringLiteral("anan-ip:10.0.3.34"));
        const RadioSettingsScope other(QStringLiteral("anan"), QStringLiteral("AA:BB:CC:DD:EE:FF"));
        check(canonical.setFeature(QStringLiteral("txProfiles"), 1, QJsonObject{
                  {QStringLiteral("active"), QStringLiteral("DX")},
                  {QStringLiteral("profiles"), QJsonArray{profile("DX", 50, 2700), profile("AM-9K", 50, 4500)}}})
              && canonical.setFeature(QStringLiteral("txPowerCalibration"), 4,
                                      QJsonObject{{QStringLiteral("bands"), QJsonObject{}}})
              && alias.setFeature(QStringLiteral("txProfiles"), 1, QJsonObject{
                  {QStringLiteral("active"), QStringLiteral("ESSB-4K")},
                  {QStringLiteral("profiles"), QJsonArray{profile("DX", 60, 2700), profile("ESSB-4K", 71, 4020)}}})
              && alias.setFeature(QStringLiteral("anan.autoAgc"), 2,
                                  QJsonObject{{QStringLiteral("enabled"), true}})
              && other.setFeature(QStringLiteral("anan.autoAgc"), 1,
                                  QJsonObject{{QStringLiteral("enabled"), false}}),
              "absorb: fixture rows written");

        const RadioSettingsMerge::Result r = RadioSettingsMerge::absorb(canonical, alias);
        check(r.merged == 1 && r.copied == 1 && r.failed.isEmpty(),
              "absorb: one feature merged, one copied, nothing failed");
        int version = 0;
        const QJsonObject profiles = canonical.featureExact(QStringLiteral("txProfiles"), &version);
        const QJsonArray list = profiles.value(QStringLiteral("profiles")).toArray();
        check(version == 1 && list.size() == 3
                  && profiles.value(QStringLiteral("active")).toString() == QLatin1String("ESSB-4K")
                  && list.at(0).toObject().value(QStringLiteral("micLevel")).toInt() == 60
                  && list.at(1).toObject().value(QStringLiteral("name")).toString() == QLatin1String("AM-9K")
                  && list.at(2).toObject().value(QStringLiteral("name")).toString() == QLatin1String("ESSB-4K"),
              "absorb: TX profiles from both paths are in the radio's own scope, alias active kept");
        const QJsonObject agc = canonical.featureExact(QStringLiteral("anan.autoAgc"), &version);
        check(version == 2 && agc.value(QStringLiteral("enabled")).toBool(),
              "absorb: an alias-only feature is copied with its schema version");
        check(canonical.featureExact(QStringLiteral("txPowerCalibration"), &version).contains(QStringLiteral("bands"))
                  && version == 4,
              "absorb: a canonical-only feature is untouched");
        check(AppSettings::instance().radioFeatureNames(alias.family(), alias.radioId()).isEmpty(),
              "absorb: the alias scope is empty afterwards");
        check(other.featureExact(QStringLiteral("anan.autoAgc"), &version).value(QStringLiteral("enabled")).toBool() == false
                  && version == 1,
              "absorb: another radio of the family is not touched");
        const RadioSettingsMerge::Result again = RadioSettingsMerge::absorb(canonical, alias);
        check(!again.touched(), "absorb: a second pass is a no-op");
        check(!RadioSettingsMerge::absorb(canonical, canonical).touched()
                  && !RadioSettingsMerge::absorb(canonical, RadioSettingsScope(QStringLiteral("hl2"), QStringLiteral("x"))).touched()
                  && !RadioSettingsMerge::absorb(canonical, RadioSettingsScope(QStringLiteral("anan"), QString())).touched(),
              "absorb: same scope, foreign family and the family-wide row are refused");
    }

    return g_failures == 0 ? 0 : 1;
}
