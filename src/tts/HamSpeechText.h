#pragma once

#include <QChar>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>

#include <algorithm>

namespace AetherSDR {

// Prepare operator text for a speech synthesizer so it comes out the way a
// ham says it, not the way a narrator reads it. A TTS model given "W1AW 59 in
// Boston on 7.188" says "double-you one A W fifty-nine ... seven point one
// eight eight" at best; on the air the operator says "Whiskey One Alpha
// Whiskey, five nine in Boston on seven point one eight eight".
//
// Rules, applied token by token so ordinary prose is left alone:
//  * A token mixing letters and digits (a callsign shape, W1AW, KK68, VE3/W1AW)
//    is spelled with the ITU phonetic alphabet; a slash is "stroke".
//  * A run of three or more digits, or a decimal, is spoken digit by digit
//    ("7188" -> "seven one eight eight", "7.188" -> "seven point one eight
//    eight"). One- and two-digit numbers are left for the model to say as
//    words ("40 meters"), except a two-digit signal report next to a report
//    cue ("you're 59", "RST 57") which is spoken as digits.
//  * Q-codes and initialisms use explicit letter-name spellings, including
//    zet for Z; callsign Z remains Zulu. Operator token overrides take priority.
//
// Header-inline and Qt-only so it is unit-testable without an engine.

struct HamSpeechOptions {
    bool phoneticCallsigns = true;   // W1AW -> Whiskey One Alpha Whiskey
    bool spokenDigits = true;        // 7.188 -> seven point one eight eight
    bool spellInitialisms = true;    // QSL -> cue ess ell, CQ -> see cue
    bool niner = false;              // 9 -> "niner"
    QHash<QString, QString> pronunciations; // upper-case token -> spoken form, operator overrides
};

namespace detail {

inline const QString& hamPhonetic(QChar c)
{
    static const QString kLetters[26] = {
        QStringLiteral("Alpha"),   QStringLiteral("Bravo"),    QStringLiteral("Charlie"),
        QStringLiteral("Delta"),   QStringLiteral("Echo"),     QStringLiteral("Foxtrot"),
        QStringLiteral("Golf"),    QStringLiteral("Hotel"),    QStringLiteral("India"),
        QStringLiteral("Juliett"), QStringLiteral("Kilo"),     QStringLiteral("Lima"),
        QStringLiteral("Mike"),    QStringLiteral("November"), QStringLiteral("Oscar"),
        QStringLiteral("Papa"),    QStringLiteral("Quebec"),   QStringLiteral("Romeo"),
        QStringLiteral("Sierra"),  QStringLiteral("Tango"),    QStringLiteral("Uniform"),
        QStringLiteral("Victor"),  QStringLiteral("Whiskey"),  QStringLiteral("X-ray"),
        QStringLiteral("Yankee"),  QStringLiteral("Zulu"),
    };
    static const QString kEmpty;
    const int idx = c.toUpper().unicode() - 'A';
    return (idx >= 0 && idx < 26) ? kLetters[idx] : kEmpty;
}

inline QString hamDigitWord(QChar c, bool niner)
{
    static const QString kDigits[10] = {
        QStringLiteral("zero"), QStringLiteral("one"),   QStringLiteral("two"),
        QStringLiteral("three"), QStringLiteral("four"), QStringLiteral("five"),
        QStringLiteral("six"),  QStringLiteral("seven"), QStringLiteral("eight"),
        QStringLiteral("nine"),
    };
    const int d = c.digitValue();
    if (d < 0 || d > 9) {
        return QString(c);
    }
    if (d == 9 && niner) {
        return QStringLiteral("niner");
    }
    return kDigits[d];
}

// Spell every character: letters phonetically, digits as words, '/' as stroke.
inline QString hamSpellPhonetic(const QString& token, bool niner)
{
    QStringList words;
    for (const QChar c : token) {
        if (c.isLetter()) {
            words << hamPhonetic(c);
        } else if (c.isDigit()) {
            words << hamDigitWord(c, niner);
        } else if (c == QLatin1Char('/')) {
            words << QStringLiteral("stroke");
        }
    }
    return words.join(QLatin1Char(' '));
}

inline QString hamSpellDigits(const QString& token, bool niner)
{
    QStringList words;
    for (const QChar c : token) {
        if (c.isDigit()) {
            words << hamDigitWord(c, niner);
        } else if (c == QLatin1Char('.') || c == QLatin1Char(',')) {
            words << QStringLiteral("point");
        }
    }
    return words.join(QLatin1Char(' '));
}

// Explicit English letter names avoid accent-dependent alphabet reading by
// the model. "zet" is this operator's requested default; callsigns retain Zulu.
// Vocabulary provenance and pronunciation decisions: docs/tts-pronunciation.md.
inline QString hamSpellLetters(const QString& token)
{
    static const QStringList names = QStringLiteral(
        "ay bee see dee ee eff gee aitch eye jay kay ell em en oh pee cue ar ess tee you vee double-you ex why zet")
        .split(QLatin1Char(' '));
    QStringList out;
    for (const QChar c : token) {
        const int index = c.toUpper().unicode() - 'A';
        if (index >= 0 && index < 26) {
            out << names[index];
        } else if (c.isDigit()) {
            out << hamDigitWord(c, false);
        }
    }
    return out.join(QLatin1Char(' '));
}

inline bool hamIsCallsignShape(const QString& t)
{
    // Letters and digits only (plus '/'), at least one of each, 3..12 chars.
    if (t.size() < 3 || t.size() > 12) {
        return false;
    }
    bool letter = false;
    bool digit = false;
    for (const QChar c : t) {
        if (c.isLetter()) {
            if (!c.isUpper()) {
                return false;   // "3rd", "mp3": lower case is prose
            }
            letter = true;
        } else if (c.isDigit()) {
            digit = true;
        } else if (c != QLatin1Char('/')) {
            return false;
        }
    }
    return letter && digit;
}

inline bool hamIsNumber(const QString& t, bool* decimal)
{
    bool digits = false;
    bool point = false;
    for (const QChar c : t) {
        if (c.isDigit()) {
            digits = true;
        } else if (c == QLatin1Char('.') && !point) {
            point = true;
        } else {
            return false;
        }
    }
    *decimal = point;
    return digits;
}

inline bool hamIsReportCue(const QString& lower)
{
    static const QSet<QString> kCues = {
        QStringLiteral("rst"),    QStringLiteral("report"),  QStringLiteral("signal"),
        QStringLiteral("you're"), QStringLiteral("youre"),   QStringLiteral("are"),
        QStringLiteral("copy"),   QStringLiteral("readability"), QStringLiteral("solid"),
    };
    return kCues.contains(lower);
}

inline const QHash<QString, QString>& hamWordMap()
{
    static const QHash<QString, QString> kMap = [] {
        QHash<QString, QString> map;
        // ARRL operating-aids common Q signals, plus QST (general call).
        // These are letter names, never expansions of a code's meaning.
        const QStringList initialisms = QStringLiteral(
            "QRA QRG QRH QRL QRM QRN QRO QRP QRQ QRS QRT QRU QRV QRX QRZ "
            "QSA QSB QSK QSL QSO QSP QST QSX QSY QTC QTH QTR "
            "CQ DX HF VHF UHF SHF SSB LSB USB CW AM FM UTC RST OM YL XYL "
            "SWL ATU PA SWR RF AGC SDR DSP DSB PTT TX RX VOX VFO RIT XIT IF AF "
            "FT8 FT4 JS8 PSK31 PSK63 PSK125 BPSK31 RTTY SSTV APRS DMR DSTAR "
            "EME DXCC IOTA WSPR").split(QLatin1Char(' '));
        for (const QString& word : initialisms) {
            map.insert(word, hamSpellLetters(word));
        }
        // Digital-mode numbers are mode names, not callsigns or frequencies.
        map.insert(QStringLiteral("PSK31"), QStringLiteral("pee ess kay thirty-one"));
        map.insert(QStringLiteral("BPSK31"), QStringLiteral("bee pee ess kay thirty-one"));
        map.insert(QStringLiteral("PSK63"), QStringLiteral("pee ess kay sixty-three"));
        map.insert(QStringLiteral("PSK125"), QStringLiteral("pee ess kay one twenty-five"));
        map.insert(QStringLiteral("JT4"), QStringLiteral("jay tee four"));
        map.insert(QStringLiteral("JT9"), QStringLiteral("jay tee nine"));
        map.insert(QStringLiteral("JT65"), QStringLiteral("jay tee sixty-five"));
        map.insert(QStringLiteral("Q65"), QStringLiteral("cue sixty-five"));
        map.insert(QStringLiteral("FST4"), QStringLiteral("eff ess tee four"));
        map.insert(QStringLiteral("FST4W"), QStringLiteral("eff ess tee four double-you"));
        map.insert(QStringLiteral("MSK144"), QStringLiteral("em ess kay one forty-four"));
        map.insert(QStringLiteral("VOX"), QStringLiteral("vox"));
        map.insert(QStringLiteral("WSPR"), QStringLiteral("whisper"));
        map.insert(QStringLiteral("DSTAR"), QStringLiteral("dee star"));
        map.insert(QStringLiteral("73"), QStringLiteral("seventy-three"));
        map.insert(QStringLiteral("88"), QStringLiteral("eighty-eight"));
        map.insert(QStringLiteral("PSE"), QStringLiteral("please"));
        map.insert(QStringLiteral("TNX"), QStringLiteral("thanks"));
        map.insert(QStringLiteral("TKS"), QStringLiteral("thanks"));
        map.insert(QStringLiteral("TU"), QStringLiteral("thank you"));
        map.insert(QStringLiteral("SRI"), QStringLiteral("sorry"));
        map.insert(QStringLiteral("AGN"), QStringLiteral("again"));
        map.insert(QStringLiteral("HI"), QStringLiteral("hi"));
        map.insert(QStringLiteral("KHZ"), QStringLiteral("kilohertz"));
        map.insert(QStringLiteral("MHZ"), QStringLiteral("megahertz"));
        map.insert(QStringLiteral("GHZ"), QStringLiteral("gigahertz"));
        map.insert(QStringLiteral("HZ"), QStringLiteral("hertz"));
        map.insert(QStringLiteral("QRZ.COM"), QStringLiteral("cue ar zet dot com"));
        return map;
    }();
    return kMap;
}

} // namespace detail

// Plain token = spoken words, never regular expressions or recursive rules.
// Validate into a temporary map so a malformed edit cannot partially apply.
inline bool hamParsePronunciations(const QString& text, QHash<QString, QString>* out,
                                  QString* error = nullptr)
{
    auto fail = [error](const QString& message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    if (text.size() > 8192) {
        return fail(QStringLiteral("Pronunciations are limited to 8192 characters."));
    }
    static const QRegularExpression tokenPattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9./+_-]{0,31}$"));
    QHash<QString, QString> parsed;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines[i].trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const int equals = line.indexOf(QLatin1Char('='));
        const QString token = line.left(equals).trimmed();
        const QString words = line.mid(equals + 1).trimmed();
        const bool control = std::any_of(words.cbegin(), words.cend(), [](QChar c) {
            return c.category() == QChar::Other_Control;
        });
        if (equals < 1 || !tokenPattern.match(token).hasMatch() || words.isEmpty()
            || words.size() > 160 || control || parsed.contains(token.toUpper()) || parsed.size() >= 128) {
            return fail(QStringLiteral("Line %1: use a unique TOKEN = spoken words (32/160 characters max).")
                            .arg(i + 1));
        }
        parsed.insert(token.toUpper(), words);
    }
    if (out) {
        *out = parsed;
    }
    if (error) {
        error->clear();
    }
    return true;
}

// Expand one token (no surrounding whitespace). Leading/trailing punctuation
// is preserved so sentence rhythm survives: "W1AW," -> "Whiskey One ... , ".
inline QString hamSpeechExpandToken(const QString& token, const QString& previousLower,
                                    const HamSpeechOptions& opt)
{
    int start = 0;
    int end = token.size();
    while (start < end && !token[start].isLetterOrNumber()) {
        ++start;
    }
    while (end > start && !token[end - 1].isLetterOrNumber()
           && token[end - 1] != QLatin1Char('/')) {
        --end;
    }
    // A trailing slash suffix like "/P" ends in a letter; a stray "/" does not.
    while (end > start && token[end - 1] == QLatin1Char('/')) {
        --end;
    }
    if (start >= end) {
        return token;
    }
    const QString head = token.left(start);
    const QString tail = token.mid(end);
    const QString core = token.mid(start, end - start);

    const QString upper = core.toUpper();
    const auto custom = opt.pronunciations.constFind(upper);
    if (custom != opt.pronunciations.constEnd()) {
        return head + custom.value() + tail;
    }
    if (opt.spellInitialisms) {
        const auto& map = detail::hamWordMap();
        // Q codes and non-word mode names are safe case-insensitively;
        // ordinary words such as "am", "if", "pa", "hi" are not abbreviations.
        const bool safeLower = upper.startsWith(QLatin1Char('Q')) || core == upper
            || upper == QLatin1String("KHZ") || upper == QLatin1String("MHZ")
            || upper == QLatin1String("GHZ") || upper == QLatin1String("HZ")
            || std::any_of(core.cbegin(), core.cend(), [](QChar c) { return c.isDigit(); });
        QString key = upper;
        if (upper.startsWith(QLatin1Char('Q')) || upper == QLatin1String("D-STAR")) {
            key.remove(QLatin1Char('-'));
            if (key != QLatin1String("QRZ.COM")) {
                key.remove(QLatin1Char('.'));
            }
        }
        const auto it = map.constFind(key);
        if (safeLower && it != map.constEnd()) {
            return head + it.value() + tail;
        }
        if (core == upper && key.size() == 3 && key.startsWith(QLatin1Char('Q'))
            && std::all_of(key.cbegin(), key.cend(), [](QChar c) {
                return c >= QLatin1Char('A') && c <= QLatin1Char('Z');
            })) {
            return head + detail::hamSpellLetters(key) + tail;
        }
        // Plural contact/confirmation nouns; don't rewrite arbitrary words.
        if (upper == QLatin1String("QSOS") || upper == QLatin1String("QSO'S")) {
            return head + QStringLiteral("cue ess ohs") + tail;
        }
        if (upper == QLatin1String("QSLS") || upper == QLatin1String("QSL'S")) {
            return head + QStringLiteral("cue ess ells") + tail;
        }
        static const QRegularExpression sMeter(QStringLiteral("^S([1-9])(?:\\+([0-9]{1,2}))?$"));
        const QRegularExpressionMatch strength = sMeter.match(core);
        if (strength.hasMatch()) {
            return head + QStringLiteral("ess ") + detail::hamSpellDigits(strength.captured(1), opt.niner)
                + (strength.captured(2).isEmpty() ? QString()
                    : QStringLiteral(" plus ") + strength.captured(2)) + tail;
        }
        // Attached units must be recognized before the callsign heuristic.
        static const QRegularExpression units(QStringLiteral(
            "^([0-9]+(?:\\.[0-9]+)?)(Hz|kHz|MHz|GHz|W|kW|m)$"));
        const QRegularExpressionMatch unit = units.match(core);
        if (unit.hasMatch()) {
            const QString number = unit.captured(1);
            const QString suffix = unit.captured(2);
            const bool frequency = suffix.endsWith(QLatin1String("Hz"));
            const QString spoken = frequency && opt.spokenDigits
                ? detail::hamSpellDigits(number, opt.niner) : number;
            QString name = frequency ? map.value(suffix.toUpper())
                : suffix == QLatin1String("W") ? QStringLiteral("watts")
                : suffix == QLatin1String("kW") ? QStringLiteral("kilowatts") : QStringLiteral("meters");
            if (!frequency && number.toDouble() == 1.0) {
                name.chop(1);
            }
            return head + spoken + QLatin1Char(' ') + name + tail;
        }
    }
    if (opt.spokenDigits && detail::hamIsReportCue(previousLower)) {
        static const QRegularExpression reportPattern(QStringLiteral("^([1-5][1-9])\\+([0-9]{1,2})$"));
        const QRegularExpressionMatch report = reportPattern.match(core);
        if (report.hasMatch()) {
            return head + detail::hamSpellDigits(report.captured(1), opt.niner)
                + QStringLiteral(" plus ") + report.captured(2) + tail;
        }
    }
    if (opt.phoneticCallsigns && detail::hamIsCallsignShape(core)) {
        return head + detail::hamSpellPhonetic(core, opt.niner) + tail;
    }
    bool decimal = false;
    if (opt.spokenDigits && detail::hamIsNumber(core, &decimal)) {
        const int digits = static_cast<int>(
            std::count_if(core.cbegin(), core.cend(), [](QChar c) { return c.isDigit(); }));
        const bool report = digits == 2 && !decimal && detail::hamIsReportCue(previousLower);
        if (decimal || digits >= 3 || report) {
            return head + detail::hamSpellDigits(core, opt.niner) + tail;
        }
    }
    return token;
}

// Expand a whole line. Whitespace runs collapse to one space; everything the
// rules do not recognise passes through untouched.
inline QString hamSpeechPrepare(const QString& text, const HamSpeechOptions& opt = {})
{
    const QStringList tokens = text.split(QRegularExpression(QStringLiteral("\\s+")),
                                          Qt::SkipEmptyParts);
    QStringList out;
    out.reserve(tokens.size());
    QString previousLower;
    for (const QString& tok : tokens) {
        out << hamSpeechExpandToken(tok, previousLower, opt);
        QString bare = tok;
        while (!bare.isEmpty() && !bare.back().isLetterOrNumber()) {
            bare.chop(1);
        }
        previousLower = bare.toLower();
    }
    return out.join(QLatin1Char(' '));
}

} // namespace AetherSDR
