#pragma once

#include <QChar>
#include <QString>
#include <QStringList>

namespace AetherSDR {

// Split an over into sentence-sized chunks so the first one can be rendered
// and put on the air while the rest are still synthesizing. Boundaries are
// sentence enders (. ! ?) followed by whitespace, and line breaks. Fragments
// shorter than `minChars` are glued to the next chunk so "73." does not
// become its own network round-trip, and anything longer than `maxChars` is
// cut at the last comma or space before the limit so a run-on paragraph
// still streams.
//
// Header-inline and Qt-only so it is unit-testable without an engine.
inline QStringList speechChunks(const QString& text, int minChars = 24, int maxChars = 280)
{
    QStringList out;
    QString current;
    auto flush = [&out, &current] {
        const QString t = current.trimmed();
        if (!t.isEmpty()) {
            out << t;
        }
        current.clear();
    };
    auto isEnder = [](QChar c) {
        return c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?');
    };

    const int n = text.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
            if (current.trimmed().size() >= minChars) {
                flush();
            } else if (!current.isEmpty()) {
                current += QLatin1Char(' ');
            }
            continue;
        }
        current += c;
        const bool atEnd = (i + 1 >= n);
        const bool boundary = isEnder(c) && (atEnd || text.at(i + 1).isSpace());
        // "7.188" and "W1AW/P." — a dot between digits is not a sentence end.
        const bool decimal = c == QLatin1Char('.') && i > 0 && i + 1 < n
                             && text.at(i - 1).isDigit() && text.at(i + 1).isDigit();
        if (boundary && !decimal && current.trimmed().size() >= minChars) {
            flush();
            continue;
        }
        if (current.size() >= maxChars) {
            int cut = current.lastIndexOf(QLatin1Char(','));
            if (cut < maxChars / 2) {
                cut = current.lastIndexOf(QLatin1Char(' '));
            }
            if (cut <= 0) {
                cut = current.size();
            }
            const QString head = current.left(cut + 1);
            const QString tail = current.mid(cut + 1);
            current = head;
            flush();
            current = tail;
        }
    }
    flush();
    return out;
}

} // namespace AetherSDR
