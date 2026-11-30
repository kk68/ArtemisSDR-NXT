#pragma once

#include <QMap>
#include <QRegularExpression>
#include <QStringList>
#include <cmath>

namespace AetherSDR {

// Conservative candidates, never a callsign assignment. Operator confirmation
// is mandatory: ASR can produce perfectly plausible but incorrect callsigns.
inline bool qsoCallsignValid(const QString& call)
{
    static const QRegularExpression pattern(
        QStringLiteral("^(?:[A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z]{1,4}(?:/[A-Z0-9]{1,4})?$"));
    return call.size() <= 18 && pattern.match(call).hasMatch();
}

inline QStringList qsoCallsignCandidates(const QString& text, const QString& own)
{
    static const QMap<QString, QString> alphabet{
        {"ALFA","A"},{"ALPHA","A"},{"BRAVO","B"},{"CHARLIE","C"},
        {"DELTA","D"},{"ECHO","E"},{"FOXTROT","F"},{"GOLF","G"},
        {"HOTEL","H"},{"INDIA","I"},{"JULIET","J"},{"JULIETT","J"},
        {"KILO","K"},{"LIMA","L"},{"MIKE","M"},{"NOVEMBER","N"},
        {"OSCAR","O"},{"PAPA","P"},{"QUEBEC","Q"},{"ROMEO","R"},
        {"SIERRA","S"},{"TANGO","T"},{"UNIFORM","U"},{"VICTOR","V"},
        {"WHISKEY","W"},{"XRAY","X"},{"YANKEE","Y"},{"ZULU","Z"},
        {"ZERO","0"},{"ONE","1"},{"TWO","2"},{"THREE","3"},{"FOUR","4"},
        {"FIVE","5"},{"SIX","6"},{"SEVEN","7"},{"EIGHT","8"},{"NINE","9"},
        {"NINER","9"}
    };
    QString normalized = text.left(4000).toUpper();
    normalized.replace(QStringLiteral("X-RAY"), QStringLiteral("XRAY"));
    const QStringList tokens = normalized.split(QRegularExpression(QStringLiteral("[^A-Z0-9/]+")), Qt::SkipEmptyParts);
    QStringList result;
    const auto append = [&](const QString& call) {
        if (call != own.toUpper() && qsoCallsignValid(call) && !result.contains(call)) {
            result.append(call);
        }
    };
    QString spelled;
    for (const QString& token : tokens) {
        if (alphabet.contains(token) || token.size() == 1) {
            spelled += alphabet.value(token, token);
        } else {
            append(spelled);
            spelled.clear();
            append(token);
        }
    }
    append(spelled);
    return result;
}

// Same default HF scale as the application's S-meter (-73 dBm = S9).
// An observation, not an assessment of readability or caller identity.
inline QString qsoStrength(float dbm)
{
    if (!std::isfinite(dbm) || dbm < -160.0f || dbm > 20.0f) {
        return {};
    }
    if (dbm > -73.0f) {
        return QStringLiteral("9 plus %1 dB").arg(qRound(dbm + 73.0f));
    }
    return QString::number(qBound(1, qRound((dbm + 127.0f) / 6.0f), 9));
}
} // namespace AetherSDR
