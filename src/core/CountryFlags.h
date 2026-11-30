#pragma once

#include <QString>

namespace AetherSDR {

class CtyDatParser;

// ---------------------------------------------------------------------------
// CountryFlags
//
// Maps a DXCC entity (as named in AD1C cty.dat) to the flag sprite that
// represents it, so a spot chip can carry the country flag the way
// ArtemisSDR-Next / ArtemisSDR do.  Ported from ArtemisSDR-Next
// Artemis.Engine/Tci/CountryData.cs (GetCountryCode / GetAssetCode and the
// alias maps), with the .NET RegionInfo sweep replaced by an explicit table
// keyed on every cty.dat entity name plus a QLocale sweep for names that a
// future cty.dat adds.
//
// Codes are lowercase keys into the flag atlas (resources/flags/atlas.json):
// ISO-3166 alpha-2 for countries ("us", "de"), the flag-icons subdivision
// codes for the home nations and the St Helena group ("gb-eng", "sh-ac").
// An empty code means "no flag" — e.g. Spratly Islands, which no single flag
// represents, or a callsign cty.dat cannot place.
// ---------------------------------------------------------------------------
namespace CountryFlags {

// cty.dat entity name ("Fed. Rep. of Germany", "England") -> flag code.
// Case-, accent- and punctuation-insensitive; "St." / "Saint", "Is." /
// "Islands" and "&" / "and" are treated alike.
QString flagCodeForCountry(const QString& ctyEntityName);

// Callsign -> flag code through the parser's longest-prefix match.  Empty
// when the parser is not loaded or the call resolves to nothing.
QString flagCodeForCallsign(const CtyDatParser& cty, const QString& callsign);

// Normalise a client-supplied flag code ("US.png", " gb-eng ") to the atlas
// key form.  Empty in, empty out.
QString normaliseFlagCode(const QString& raw);

} // namespace CountryFlags

} // namespace AetherSDR
