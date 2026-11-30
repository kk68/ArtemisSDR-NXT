#pragma once

// Product identity for the ArtemisSDR-NXT build of this tree.
//
// ArtemisSDR-NXT is a modified version of AetherSDR
// (https://github.com/aethersdr/AetherSDR, GPL v3) maintained by K0KOZ.
// Every user-visible name, data folder and project link comes from here, so
// the product name is not scattered through the code.
//
// Deliberately NOT changed by the rebrand (internal or wire-compatibility
// identifiers): the AetherSDR:: C++ namespace, log categories, settings keys,
// file-format tags inside saved files, the keychain service name, and the
// "AetherSDR" program name the Flex radio / SmartLink protocol is given.

#include <QString>

namespace AetherSDR::AppIdentity {

// Product name shown to users and used for QCoreApplication
// application/organization names.
inline constexpr char kAppName[] = "ArtemisSDR-NXT";

// Folder name under the platform config / data / documents locations.
inline constexpr char kDataDirName[] = "ArtemisSDR-NXT";

// Folder name the upstream AetherSDR (and the AetherSunSDR build) used. Read
// once, by LegacySettingsImport, to bring the operator's settings across.
inline constexpr char kLegacyDataDirName[] = "AetherSDR";

// Project home, releases and issue tracker.
inline constexpr char kRepoUrl[] = "https://github.com/kk68/ArtemisSDR-NXT";
inline constexpr char kReleasesLatestUrl[] =
    "https://github.com/kk68/ArtemisSDR-NXT/releases/latest";
inline constexpr char kReleasesLatestApi[] =
    "https://api.github.com/repos/kk68/ArtemisSDR-NXT/releases/latest";
inline constexpr char kReleaseByTagApi[] =
    "https://api.github.com/repos/kk68/ArtemisSDR-NXT/releases/tags/%1";
inline constexpr char kIssuesUrl[] = "https://github.com/kk68/ArtemisSDR-NXT/issues";
inline constexpr char kNewIssueUrl[] = "https://github.com/kk68/ArtemisSDR-NXT/issues/new";

// The upstream project this build is based on (attribution).
inline constexpr char kUpstreamName[] = "AetherSDR";
inline constexpr char kUpstreamUrl[] = "https://github.com/aethersdr/AetherSDR";

inline QString appName() { return QString::fromLatin1(kAppName); }
inline QString dataDirName() { return QString::fromLatin1(kDataDirName); }

} // namespace AetherSDR::AppIdentity
