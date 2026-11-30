#include "CountryFlags.h"
#include "CtyDatParser.h"

#include <QHash>
#include <QLocale>
#include <QStringList>

#include <iterator>

namespace AetherSDR {
namespace CountryFlags {

namespace {

// Same normalisation as ArtemisSDR-Next CountryData.NormaliseCountryName:
// drop diacritics, "&" -> " AND ", non-alphanumerics -> space, uppercase,
// then expand the cty.dat shorthands so "St. Helena" == "Saint Helena" and
// "N.Z. Subantarctic Is." == "New Zealand Subantarctic Islands".
QString normaliseName(const QString& value)
{
    const QString decomposed = value.trimmed().normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(decomposed.size() + 8);
    for (const QChar ch : decomposed) {
        if (ch.category() == QChar::Mark_NonSpacing) continue;
        if (ch == QLatin1Char('&')) { out += QStringLiteral(" AND "); continue; }
        if (ch.isLetterOrNumber()) out += ch.toUpper();
        else out += QLatin1Char(' ');
    }
    QString n = QLatin1Char(' ') + out.simplified() + QLatin1Char(' ');
    n.replace(QStringLiteral(" N Z "),  QStringLiteral(" NEW ZEALAND "));
    n.replace(QStringLiteral(" ST "),   QStringLiteral(" SAINT "));
    n.replace(QStringLiteral(" IS "),   QStringLiteral(" ISLANDS "));
    n.replace(QStringLiteral(" INTL "), QStringLiteral(" INTERNATIONAL "));
    n.replace(QStringLiteral(" CTR "),  QStringLiteral(" CENTRE "));
    return n.simplified();
}

struct NameCode { const char* name; const char* code; };

// Every entity name in the bundled cty.dat, plus the ArtemisSDR alias
// spellings, so the lookup never depends on QLocale's naming.  The choice
// of flag follows ArtemisSDR-Next (CountryData.cs alias maps): territories
// take their administering country's flag; the home nations and the St
// Helena group get their own; Spratly Islands gets none.
constexpr NameCode kTable[] = {
    {"Afghanistan", "af"}, {"African Italy", "it"},
    {"Agalega & St. Brandon", "mu"}, {"Agalega and Saint Brandon", "mu"},
    {"Aland Islands", "ax"}, {"Alaska", "us"}, {"Albania", "al"}, {"Algeria", "dz"},
    {"American Samoa", "as"}, {"Amsterdam & St. Paul Is.", "tf"},
    {"Andaman & Nicobar Is.", "in"}, {"Andorra", "ad"}, {"Angola", "ao"},
    {"Anguilla", "ai"}, {"Annobon Island", "gq"}, {"Annobon", "gq"},
    {"Antarctica", "aq"}, {"Antigua & Barbuda", "ag"}, {"Argentina", "ar"},
    {"Armenia", "am"}, {"Aruba", "aw"}, {"Ascension Island", "sh-ac"},
    {"Ascension", "sh-ac"}, {"Asiatic Russia", "ru"}, {"Asiatic Turkey", "tr"},
    {"Austral Islands", "pf"}, {"Australia", "au"}, {"Austria", "at"},
    {"Aves Island", "ve"}, {"Isla de Aves", "ve"}, {"Azerbaijan", "az"},
    {"Azores", "pt"}, {"Bahamas", "bs"}, {"Bahrain", "bh"},
    {"Baker & Howland Islands", "um"}, {"Howland & Baker Islands", "um"},
    {"Balearic Islands", "es"}, {"Banaba Island", "ki"}, {"Bangladesh", "bd"},
    {"Barbados", "bb"}, {"Bear Island", "sj"}, {"Belarus", "by"}, {"Belgium", "be"},
    {"Belize", "bz"}, {"Benin", "bj"}, {"Bermuda", "bm"}, {"Bhutan", "bt"},
    {"Bolivia", "bo"}, {"Bonaire", "bq"}, {"Bosnia-Herzegovina", "ba"},
    {"Botswana", "bw"}, {"Bouvet", "bv"}, {"Bouvet Island", "bv"}, {"Brazil", "br"},
    {"British Virgin Islands", "vg"}, {"Brunei Darussalam", "bn"}, {"Brunei", "bn"},
    {"Bulgaria", "bg"}, {"Burkina Faso", "bf"}, {"Burundi", "bi"}, {"Cambodia", "kh"},
    {"Cameroon", "cm"}, {"Canada", "ca"}, {"Canary Islands", "es"},
    {"Cape Verde", "cv"}, {"Cayman Islands", "ky"}, {"Central African Republic", "cf"},
    {"Central Kiribati", "ki"}, {"Ceuta & Melilla", "es"}, {"Chad", "td"},
    {"Chagos Islands", "io"}, {"Chatham Islands", "nz"}, {"Chesterfield Islands", "nc"},
    {"Chile", "cl"}, {"China", "cn"}, {"Christmas Island", "cx"},
    {"Clipperton Island", "cp"}, {"Cocos (Keeling) Islands", "cc"},
    {"Cocos Island", "cr"}, {"Colombia", "co"}, {"Comoros", "km"},
    {"Conway Reef", "fj"}, {"Corsica", "fr"}, {"Costa Rica", "cr"},
    {"Cote d'Ivoire", "ci"}, {"Crete", "gr"}, {"Croatia", "hr"},
    {"Crozet Island", "tf"}, {"Cuba", "cu"}, {"Curacao", "cw"},
    {"Culebra & Vieques", "pr"}, {"Cyprus", "cy"}, {"Czech Republic", "cz"},
    {"DPR of Korea", "kp"}, {"North Korea", "kp"}, {"Dem. Rep. of the Congo", "cd"},
    {"Democratic Republic of the Congo", "cd"}, {"Denmark", "dk"},
    {"Desecheo Island", "pr"}, {"Djibouti", "dj"}, {"Dodecanese", "gr"},
    {"Dominica", "dm"}, {"Dominican Republic", "do"}, {"Ducie Island", "pn"},
    {"East Malaysia", "my"}, {"Easter Island", "cl"}, {"Eastern Kiribati", "ki"},
    {"Ecuador", "ec"}, {"Egypt", "eg"}, {"El Salvador", "sv"}, {"England", "gb-eng"},
    {"Equatorial Guinea", "gq"}, {"Eritrea", "er"}, {"Estonia", "ee"},
    {"Ethiopia", "et"}, {"European Russia", "ru"}, {"European Turkey", "tr"},
    {"Falkland Islands", "fk"}, {"Faroe Islands", "fo"},
    {"Fed. Rep. of Germany", "de"}, {"Germany", "de"}, {"Fernando de Noronha", "br"},
    {"Fiji", "fj"}, {"Finland", "fi"}, {"France", "fr"}, {"Franz Josef Land", "ru"},
    {"French Guiana", "gf"}, {"French Polynesia", "pf"}, {"Gabon", "ga"},
    {"Galapagos Islands", "ec"}, {"Georgia", "ge"}, {"Ghana", "gh"},
    {"Gibraltar", "gi"}, {"Glorioso Islands", "tf"}, {"Greece", "gr"},
    {"Greenland", "gl"}, {"Grenada", "gd"}, {"Guadeloupe", "gp"}, {"Guam", "gu"},
    {"Guantanamo Bay", "cu"}, {"Guatemala", "gt"}, {"Guernsey", "gg"},
    {"Guinea", "gn"}, {"Guinea-Bissau", "gw"}, {"Guyana", "gy"}, {"Haiti", "ht"},
    {"Hawaii", "us"}, {"Heard Island", "hm"}, {"Honduras", "hn"},
    {"Hong Kong", "hk"}, {"Hungary", "hu"}, {"ITU HQ", "un"},
    {"International Telecommunication Union Headquarters", "un"},
    {"Iceland", "is"}, {"India", "in"}, {"Indonesia", "id"}, {"Iran", "ir"},
    {"Iraq", "iq"}, {"Ireland", "ie"}, {"Isle of Man", "im"}, {"Israel", "il"},
    {"Italy", "it"}, {"Jamaica", "jm"}, {"Jan Mayen", "sj"}, {"Japan", "jp"},
    {"Jersey", "je"}, {"Johnston Island", "um"}, {"Jordan", "jo"},
    {"Juan Fernandez Islands", "cl"}, {"Juan de Nova, Europa", "tf"},
    {"Kaliningrad", "ru"}, {"Kazakhstan", "kz"}, {"Kenya", "ke"},
    {"Kerguelen Islands", "tf"}, {"Kermadec Islands", "nz"},
    {"Kingdom of Eswatini", "sz"}, {"Eswatini", "sz"}, {"Kure Island", "um"},
    {"Kuwait", "kw"}, {"Kyrgyzstan", "kg"}, {"Lakshadweep Islands", "in"},
    {"Laos", "la"}, {"Latvia", "lv"}, {"Lebanon", "lb"}, {"Lesotho", "ls"},
    {"Liberia", "lr"}, {"Libya", "ly"}, {"Liechtenstein", "li"},
    {"Lithuania", "lt"}, {"Lord Howe Island", "au"}, {"Luxembourg", "lu"},
    {"Macao", "mo"}, {"Macquarie Island", "au"}, {"Madagascar", "mg"},
    {"Madeira Islands", "pt"}, {"Madeira", "pt"}, {"Malawi", "mw"},
    {"Maldives", "mv"}, {"Mali", "ml"}, {"Malpelo Island", "co"}, {"Malta", "mt"},
    {"Malyj Vysotskij Island", "ru"}, {"Mariana Islands", "mp"},
    {"Market Reef", "ax"}, {"Marquesas Islands", "pf"}, {"Marshall Islands", "mh"},
    {"Martinique", "mq"}, {"Mauritania", "mr"}, {"Mauritius", "mu"},
    {"Mayotte", "yt"}, {"Mellish Reef", "au"}, {"Mexico", "mx"},
    {"Micronesia", "fm"}, {"Midway Island", "um"}, {"Minami Torishima", "jp"},
    {"Moldova", "md"}, {"Monaco", "mc"}, {"Mona Island", "pr"},
    {"Mongolia", "mn"}, {"Montenegro", "me"}, {"Montserrat", "ms"},
    {"Morocco", "ma"}, {"Mount Athos", "gr"}, {"Mozambique", "mz"},
    {"Myanmar", "mm"}, {"N.Z. Subantarctic Is.", "nz"},
    {"New Zealand Subantarctic Islands", "nz"}, {"Namibia", "na"}, {"Nauru", "nr"},
    {"Navassa Island", "um"}, {"Nepal", "np"}, {"Netherlands", "nl"},
    {"New Caledonia", "nc"}, {"New Zealand", "nz"}, {"Nicaragua", "ni"},
    {"Niger", "ne"}, {"Nigeria", "ng"}, {"Niue", "nu"}, {"Norfolk Island", "nf"},
    {"North Cook Islands", "ck"}, {"North Macedonia", "mk"},
    {"Northern Ireland", "gb-nir"}, {"Norway", "no"}, {"Ogasawara", "jp"},
    {"Ogasawara Islands", "jp"}, {"Okinawa", "jp"}, {"Oman", "om"},
    {"Pakistan", "pk"}, {"Palau", "pw"}, {"Palestine", "ps"},
    {"Palmyra & Jarvis Islands", "um"}, {"Panama", "pa"},
    {"Papua New Guinea", "pg"}, {"Paraguay", "py"}, {"Peru", "pe"},
    {"Peter 1 Island", "bv"}, {"Peter I Island", "bv"}, {"Philippines", "ph"},
    {"Pitcairn Island", "pn"}, {"Poland", "pl"}, {"Portugal", "pt"},
    {"Pr. Edward & Marion Is.", "za"}, {"Pratas Island", "tw"},
    {"Puerto Rico", "pr"}, {"Qatar", "qa"}, {"Republic of Korea", "kr"},
    {"South Korea", "kr"}, {"Republic of Kosovo", "xk"},
    {"Republic of South Sudan", "ss"}, {"Republic of the Congo", "cg"},
    {"Reunion Island", "re"}, {"Revillagigedo", "mx"}, {"Rodriguez Island", "mu"},
    {"Rodrigues Island", "mu"}, {"Romania", "ro"}, {"Rotuma Island", "fj"},
    {"Russia", "ru"}, {"Rwanda", "rw"}, {"Saba & St. Eustatius", "bq"},
    {"Sable Island", "ca"}, {"Samoa", "ws"}, {"San Andres & Providencia", "co"},
    {"San Felix & San Ambrosio", "cl"}, {"San Marino", "sm"},
    {"Sao Tome & Principe", "st"}, {"Sardinia", "it"}, {"Saudi Arabia", "sa"},
    {"Scarborough Reef", "cn"}, {"Scarborough Shoal", "cn"}, {"Scotland", "gb-sct"},
    {"Senegal", "sn"}, {"Serbia", "rs"}, {"Seychelles", "sc"},
    {"Shetland Islands", "gb"}, {"Sicily", "it"}, {"Sierra Leone", "sl"},
    {"Singapore", "sg"}, {"Sint Maarten", "sx"}, {"Slovak Republic", "sk"},
    {"Slovakia", "sk"}, {"Slovenia", "si"}, {"Solomon Islands", "sb"},
    {"Somalia", "so"}, {"South Africa", "za"}, {"Republic of South Africa", "za"},
    {"South Cook Islands", "ck"}, {"South Georgia Island", "gs"},
    {"South Orkney Islands", "aq"}, {"South Sandwich Islands", "gs"},
    {"South Shetland Islands", "aq"}, {"Sov Mil Order of Malta", "mt"},
    {"Spain", "es"}, {"Spratly Islands", ""}, {"Sri Lanka", "lk"},
    {"St. Barthelemy", "bl"}, {"St. Helena", "sh-hl"}, {"St. Kitts & Nevis", "kn"},
    {"St. Lucia", "lc"}, {"St. Martin", "mf"}, {"St. Paul Island", "ca"},
    {"St. Peter & St. Paul", "br"}, {"St. Pierre & Miquelon", "pm"},
    {"St. Vincent", "vc"}, {"Sudan", "sd"}, {"Suriname", "sr"}, {"Svalbard", "sj"},
    {"Swains Island", "as"}, {"Sweden", "se"}, {"Switzerland", "ch"},
    {"Syria", "sy"}, {"Taiwan", "tw"}, {"Tajikistan", "tj"}, {"Tanzania", "tz"},
    {"Temotu Province", "sb"}, {"Thailand", "th"}, {"The Gambia", "gm"},
    {"Gambia", "gm"}, {"Timor - Leste", "tl"}, {"East Timor", "tl"}, {"Togo", "tg"},
    {"Tokelau Islands", "tk"}, {"Tonga", "to"}, {"Trindade & Martim Vaz", "br"},
    {"Trinidad & Tobago", "tt"}, {"Tristan da Cunha & Gough", "sh-ta"},
    {"Tristan da Cunha", "sh-ta"}, {"Tromelin Island", "tf"}, {"Tunisia", "tn"},
    {"Turkmenistan", "tm"}, {"Turks & Caicos Islands", "tc"}, {"Tuvalu", "tv"},
    {"UK Base Areas on Cyprus", "gb"}, {"US Virgin Islands", "vi"},
    {"Uganda", "ug"}, {"Ukraine", "ua"}, {"United Arab Emirates", "ae"},
    {"United Nations HQ", "un"}, {"United Nations Headquarters", "un"},
    {"United States", "us"}, {"Uruguay", "uy"}, {"Uzbekistan", "uz"},
    {"Vanuatu", "vu"}, {"Vatican City", "va"}, {"Venezuela", "ve"},
    {"Vienna Intl Ctr", "un"}, {"Vietnam", "vn"}, {"Viet Nam", "vn"},
    {"Wake Island", "um"}, {"Wales", "gb-wls"}, {"Wallis & Futuna Islands", "wf"},
    {"West Malaysia", "my"}, {"Western Kiribati", "ki"}, {"Western Sahara", "eh"},
    {"Willis Island", "au"}, {"Yemen", "ye"}, {"Zambia", "zm"}, {"Zimbabwe", "zw"},
};

const QHash<QString, QString>& nameTable()
{
    static const QHash<QString, QString> table = [] {
        QHash<QString, QString> t;
        t.reserve(int(std::size(kTable)) + 300);
        // QLocale sweep first (the .NET RegionInfo equivalent), so a plain
        // country name a future cty.dat introduces still resolves...
        for (int i = int(QLocale::AnyTerritory) + 1; i <= int(QLocale::LastTerritory); ++i) {
            const auto terr = static_cast<QLocale::Territory>(i);
            const QString code = QLocale::territoryToCode(terr).toLower();
            if (code.size() != 2) continue;
            t.insert(normaliseName(QLocale::territoryToString(terr)), code);
        }
        // ...and the explicit cty.dat table on top so it wins every tie.
        for (const NameCode& nc : kTable)
            t.insert(normaliseName(QString::fromUtf8(nc.name)), QString::fromUtf8(nc.code));
        return t;
    }();
    return table;
}

} // namespace

QString flagCodeForCountry(const QString& ctyEntityName)
{
    const QString key = normaliseName(ctyEntityName);
    if (key.isEmpty()) return {};
    return nameTable().value(key);
}

QString flagCodeForCallsign(const CtyDatParser& cty, const QString& callsign)
{
    if (!cty.isLoaded() || callsign.trimmed().isEmpty()) return {};
    const DxccEntity* e = cty.entityForCallsign(callsign.trimmed());
    if (!e) return {};
    return flagCodeForCountry(e->name);
}

QString normaliseFlagCode(const QString& raw)
{
    QString s = raw.trimmed().toLower();
    if (s.endsWith(QStringLiteral(".png"))) s.chop(4);
    return s;
}

} // namespace CountryFlags
} // namespace AetherSDR
