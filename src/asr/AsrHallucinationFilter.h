#pragma once

#include <QChar>
#include <QSet>
#include <QString>
#include <QStringList>

namespace AetherSDR {

// Whisper was trained on captioned web video, and on silence or noise it emits
// the captions that follow silence there: "Thank you.", "Thanks for watching.",
// "[Music]", a lone "you", or one word looped over and over. On HF the energy
// VAD opens segments on static all the time, so whole decodes of exactly that
// arrive between overs — one "Thank you." per buffer cap, as observed.
//
// Recognise the WHOLE-DECODE case only. A phrase inside real speech is left
// alone: a ham can and does say "thank you" at the end of an over.
//
// Header-inline and Qt-only so it is unit-testable without an engine.

// Lower-case, letters/digits only, single spaces: "Thank you." -> "thank you".
inline QString asrNormalizeForHallucinationCheck(const QString& text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) {
            out += c.toLower();
        } else if (!out.isEmpty() && !out.endsWith(QLatin1Char(' '))) {
            out += QLatin1Char(' ');
        }
    }
    return out.trimmed();
}

// True when the decode as a whole is a known silence/noise hallucination and
// should be treated as "nothing decoded".
inline bool asrIsHallucination(const QString& text)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        return true;
    }
    // Whisper's sound tags: "[Music]", "(applause)", "♪ ♪".
    if ((t.startsWith(QLatin1Char('[')) && t.endsWith(QLatin1Char(']')))
        || (t.startsWith(QLatin1Char('(')) && t.endsWith(QLatin1Char(')')))
        || t.startsWith(QChar(0x266A)) || t.startsWith(QChar(0x266B))) {
        return true;
    }
    const QString n = asrNormalizeForHallucinationCheck(t);
    if (n.isEmpty()) {
        return true; // punctuation only
    }
    static const QSet<QString> kPhrases = {
        QStringLiteral("thank you"),
        QStringLiteral("thank you very much"),
        QStringLiteral("thank you so much"),
        QStringLiteral("thanks"),
        QStringLiteral("thanks for watching"),
        QStringLiteral("thank you for watching"),
        QStringLiteral("thanks for listening"),
        QStringLiteral("thank you for listening"),
        QStringLiteral("thank you for watching and see you next time"),
        QStringLiteral("thanks for watching and see you next time"),
        QStringLiteral("see you next time"),
        QStringLiteral("see you in the next video"),
        QStringLiteral("subscribe"),
        QStringLiteral("please subscribe"),
        QStringLiteral("like and subscribe"),
        QStringLiteral("subtitles by the amara org community"),
        QStringLiteral("subtitles by amara org"),
        QStringLiteral("subtitles by"),
        QStringLiteral("bye"),
        QStringLiteral("bye bye"),
        QStringLiteral("goodbye"),
        QStringLiteral("you"),
        QStringLiteral("the end"),
        QStringLiteral("music"),
        QStringLiteral("applause"),
        QStringLiteral("laughter"),
        QStringLiteral("silence"),
        QStringLiteral("all right"),
        QStringLiteral("okay"),
        QStringLiteral("ok"),
        QStringLiteral("so"),
        QStringLiteral("oh"),
        QStringLiteral("um"),
        QStringLiteral("uh"),
        QStringLiteral("hmm"),
        QStringLiteral("mm"),
        QStringLiteral("mm hmm"),
        QStringLiteral("yeah"),
        QStringLiteral("yep"),
    };
    if (kPhrases.contains(n)) {
        return true;
    }
    // Repetition loop: the decoder stuck on one or two words ("QSY, QSY, QSY,
    // QSY, QSY, QSY…"). Real speech of six or more words has more variety
    // than a third unique; "CQ CQ CQ de K5PTB K5PTB K5PTB" still passes.
    const QStringList words = n.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.size() >= 6) {
        const QSet<QString> unique(words.cbegin(), words.cend());
        if (unique.size() * 3 <= words.size()) {
            return true;
        }
    }
    return false;
}

} // namespace AetherSDR
