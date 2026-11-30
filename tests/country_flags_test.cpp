// country_flags_test — the callsign -> country flag resolver behind the
// flag on spot chips (CountryFlags + the bundled flag atlas metadata).
//
// Checks, against the real bundled resources:
//   * every DXCC entity in resources/cty.dat resolves to a flag the atlas
//     actually holds (or to the deliberate "no flag" for Spratly Islands),
//     so a cty.dat refresh that adds an entity name fails here, not on the
//     panadapter;
//   * the ArtemisSDR alias spellings and the normaliser's shorthand
//     expansions land on the same flag;
//   * callsign resolution goes through the prefix table, including the
//     home nations, /portable calls and unknown calls.

#include "core/CountryFlags.h"
#include "core/CtyDatParser.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

#include <cstdio>
#include <cstdlib>

using namespace AetherSDR;

static int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (0)

#define CHECK_EQ(actual, expected) do { \
    const QString a_ = (actual); const QString e_ = (expected); \
    if (a_ != e_) { \
        std::fprintf(stderr, "FAIL %s:%d: %s == \"%s\", expected \"%s\"\n", \
                     __FILE__, __LINE__, #actual, qPrintable(a_), qPrintable(e_)); \
        ++g_failures; \
    } \
} while (0)

static QSet<QString> atlasCodes()
{
    QSet<QString> codes;
    QFile f(QStringLiteral(":/flags/atlas.json"));
    if (!f.open(QIODevice::ReadOnly)) return codes;
    const QJsonObject sprites =
        QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("sprites")).toObject();
    for (auto it = sprites.constBegin(); it != sprites.constEnd(); ++it)
        codes.insert(CountryFlags::normaliseFlagCode(it.key()));
    return codes;
}

static QStringList ctyEntityNames()
{
    QStringList names;
    QFile f(QStringLiteral(":/cty.dat"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return names;
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine();
        // Header lines start in column 0; prefix continuation lines are indented.
        if (line.isEmpty() || line.at(0).isSpace()) continue;
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon > 0) names << line.left(colon).trimmed();
    }
    return names;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // ── Atlas metadata is present and looks like the ArtemisSDR sheet ──
    const QSet<QString> codes = atlasCodes();
    CHECK(codes.size() > 250);
    CHECK(codes.contains(QStringLiteral("us")));
    CHECK(codes.contains(QStringLiteral("gb-sct")));
    CHECK(codes.contains(QStringLiteral("sh-ac")));

    // ── Every cty.dat entity resolves to a real sprite ──
    const QStringList names = ctyEntityNames();
    CHECK(names.size() > 300);
    int unresolved = 0;
    for (const QString& name : names) {
        const QString code = CountryFlags::flagCodeForCountry(name);
        if (name == QStringLiteral("Spratly Islands")) {
            CHECK(code.isEmpty());
            continue;
        }
        if (code.isEmpty() || !codes.contains(code)) {
            std::fprintf(stderr, "unresolved cty.dat entity: \"%s\" -> \"%s\"\n",
                         qPrintable(name), qPrintable(code));
            ++unresolved;
        }
    }
    CHECK(unresolved == 0);

    // ── Name normalisation: aliases, shorthand, accents, case ──
    CHECK_EQ(CountryFlags::flagCodeForCountry("Fed. Rep. of Germany"), "de");
    CHECK_EQ(CountryFlags::flagCodeForCountry("GERMANY"), "de");
    CHECK_EQ(CountryFlags::flagCodeForCountry("St. Helena"), "sh-hl");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Saint Helena"), "sh-hl");
    CHECK_EQ(CountryFlags::flagCodeForCountry("N.Z. Subantarctic Is."), "nz");
    CHECK_EQ(CountryFlags::flagCodeForCountry("New Zealand Subantarctic Islands"), "nz");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Ceuta and Melilla"), "es");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Ceuta & Melilla"), "es");
    CHECK_EQ(CountryFlags::flagCodeForCountry(QString::fromUtf8("Annob\xC3\xB3n")), "gq");
    CHECK_EQ(CountryFlags::flagCodeForCountry("England"), "gb-eng");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Wales"), "gb-wls");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Vienna Intl Ctr"), "un");
    CHECK_EQ(CountryFlags::flagCodeForCountry(""), "");
    CHECK_EQ(CountryFlags::flagCodeForCountry("Atlantis"), "");
    // QLocale sweep covers a plain country name the explicit table lacks.
    CHECK_EQ(CountryFlags::flagCodeForCountry("Czechia"), "cz");

    // ── Client-supplied codes ──
    CHECK_EQ(CountryFlags::normaliseFlagCode(" US.png "), "us");
    CHECK_EQ(CountryFlags::normaliseFlagCode("GB-ENG"), "gb-eng");
    CHECK_EQ(CountryFlags::normaliseFlagCode(""), "");

    // ── Callsign path through the prefix table ──
    CtyDatParser cty;
    CHECK(cty.loadFromResource(QStringLiteral(":/cty.dat")));
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "TI2CC"), "cr");    // the screenshot trio
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "EH3ST"), "es");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "VU2RVE"), "in");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "KK68"), "us");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "kk68"), "us");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "G4ABC"), "gb-eng");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "GM4ABC"), "gb-sct");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "GW4ABC"), "gb-wls");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "DL1ABC"), "de");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "JA1ABC"), "jp");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "KH6ABC"), "us");   // Hawaii -> US flag
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "ZD8ABC"), "sh-ac");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "DL1ABC/P"), "de");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "1S1ABC"), "");      // Spratly: no flag
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, ""), "");
    CHECK_EQ(CountryFlags::flagCodeForCallsign(cty, "QRM"), "");         // no prefix -> no flag
    CtyDatParser empty;
    CHECK_EQ(CountryFlags::flagCodeForCallsign(empty, "KK68"), "");

    if (g_failures) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("country_flags_test: all checks passed\n");
    return EXIT_SUCCESS;
}
