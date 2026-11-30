// =================================================================
// src/core/RadioSettingsMerge.h  (AetherSunSDR)
// =================================================================
// One radio, one settings scope. A manual endpoint (Connect by IP, a
// bridge on the shack laptop, a routed subnet) used to get a synthetic
// identity ("anan-ip:<addr>", "sunsdr-bridge:<addr>") because nothing
// asked the radio who it was, while LAN discovery keyed the same radio
// by its own serial (the ANAN's MAC). Every feature document (TX
// profiles, operating state, band memories, calibration) then existed
// twice and diverged with the path the operator happened to use.
//
// The connection panel now resolves the radio's identity before it
// connects (a unicast discovery probe to the endpoint). This helper
// folds whatever a synthetic scope still holds into the radio's own
// scope on the next connect, so nothing from either path is lost:
//   - a feature only the alias has is copied as it is;
//   - a feature both have is merged document-wise: objects recurse,
//     arrays of {name: ...} objects union by name, and on a plain
//     conflict the alias (the endpoint the operator is using right now)
//     wins;
//   - the alias rows are removed once the canonical write succeeded.
// The merge is a pure function of two JSON documents, so the tests need
// no radio and no socket.
// =================================================================
#pragma once

#include "RadioSettingsScope.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace AetherSDR {

class RadioSettingsMerge {
public:
    struct Result {
        int merged = 0;          // features present on both sides, merged
        int copied = 0;          // features only the alias had, copied
        QStringList failed;      // features left in place because a write failed
        [[nodiscard]] bool touched() const { return merged + copied > 0 || !failed.isEmpty(); }
    };

    // `over` wins on a plain conflict; objects recurse; arrays through
    // mergeArrays(). Keys only `base` has are kept.
    [[nodiscard]] static QJsonObject mergeDocuments(const QJsonObject& base,
                                                    const QJsonObject& over);
    // Two arrays of objects that all carry a string "name" are unioned by
    // name (base order first, new names appended, same-name entries merged
    // with `over` winning). Anything else: `over` replaces `base`.
    [[nodiscard]] static QJsonArray mergeArrays(const QJsonArray& base,
                                                const QJsonArray& over);

    // The synthetic identities a manual endpoint of this family used before
    // it could resolve the radio's own; empty for families that never had one.
    [[nodiscard]] static QStringList legacyEndpointIds(const QString& family,
                                                       const QString& address);

    // Fold every feature row of `alias` into `canonical` and remove it from
    // `alias`. No-op when the two are the same scope, differ in family, or
    // either radio id is empty (the family-wide default row is never an alias).
    static Result absorb(const RadioSettingsScope& canonical,
                         const RadioSettingsScope& alias);
};

} // namespace AetherSDR
