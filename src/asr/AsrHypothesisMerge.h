#pragma once

#include <QChar>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <vector>

namespace AetherSDR {

// Merging successive decodes of ONE growing utterance into the text shown for it.
//
// Whisper is re-run on the open utterance about once a second (live text) and
// once more when it closes (final). Each run is an independent decode of the
// whole buffer, and on a long noisy stretch — typically when a second, stronger
// station starts talking — a later run often starts its transcript at the new
// speaker and drops everything before. Observed on 40 m:
//
//   7.0 s  "Oh, the logger is down. KB6WJ, 7-2, Rob. 7-2, Chris."
//   8.3 s  "7-3 Chris, KB1U2."
//
// Replacing the shown text wholesale with each run therefore deletes text the
// operator has already read. Instead, align the new run against the shown text
// with a word-level longest-common-subsequence and look at where the two first
// agree, at shown word i and new word j:
//
//   - the shown words before i and the new words before j describe the same
//     stretch of audio (the new run may have re-worded it, or dropped a word
//     such as "and" in the middle — both are ordinary refinements), so the new
//     run's version is used for that stretch and everything after it;
//   - but when the new run starts at (or one word before) the first agreement
//     (j <= 1) and the shown text has MORE words before it (i > j), the excess
//     is what the new run dropped from the start: keep those shown words, then
//     the whole new run. When the new run has two or more words of its own
//     before the agreement (j >= 2) it re-rendered that stretch rather than
//     dropping it — translation does this constantly ("I was waiting for…" vs
//     "I'm going to take a break and…") — and stitching the old rendering in
//     front of the new one would duplicate it, so the new run is taken whole;
//   - no agreement worth trusting (fewer than two shared words): a much
//     shorter new run dropped the start — keep the shown text and append only
//     the new run's non-overlapping tail; otherwise trust the newer decode,
//     and report that through `unalignedReplace` so the caller can veto it:
//     two decodes of the same audio that share no words at all mean whisper
//     is guessing, and the caller holds the confidences to pick the better
//     guess (observed on air: "to something else. What do you think?" at
//     0.62 flipping to "from the company of particular" at 0.33 and back).
//
// Word comparison is case-insensitive and ignores punctuation. Header-inline,
// Qt-only, so it is unit-testable without an engine.

inline QString asrMergeNormWord(const QString& w)
{
    int a = 0;
    int b = static_cast<int>(w.size());
    while (a < b && !w.at(a).isLetterOrNumber()) ++a;
    while (b > a && !w.at(b - 1).isLetterOrNumber()) --b;
    return w.mid(a, b - a).toLower();
}

inline QString asrMergeHypotheses(const QString& prev, const QString& next,
                                  bool* unalignedReplace = nullptr)
{
    if (unalignedReplace != nullptr) {
        *unalignedReplace = false;
    }
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    const QStringList pw = prev.split(ws, Qt::SkipEmptyParts);
    const QStringList nw = next.split(ws, Qt::SkipEmptyParts);
    if (pw.isEmpty()) {
        return next.trimmed();
    }
    if (nw.isEmpty()) {
        return prev.trimmed();
    }
    const int n = static_cast<int>(pw.size());
    const int m = static_cast<int>(nw.size());
    std::vector<QString> pn(n);
    std::vector<QString> nn(m);
    for (int i = 0; i < n; ++i) pn[i] = asrMergeNormWord(pw.at(i));
    for (int j = 0; j < m; ++j) nn[j] = asrMergeNormWord(nw.at(j));

    // Longest common subsequence over normalized words (punctuation-only
    // tokens normalize to "" and never match). Utterances are a few dozen
    // words, so the quadratic table is trivial.
    std::vector<std::vector<int>> lcs(n + 1, std::vector<int>(m + 1, 0));
    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (!pn[i].isEmpty() && pn[i] == nn[j]) {
                lcs[i][j] = lcs[i + 1][j + 1] + 1;
            } else {
                lcs[i][j] = std::max(lcs[i + 1][j], lcs[i][j + 1]);
            }
        }
    }
    if (lcs[0][0] >= 2) {
        // Walk to the first agreeing pair on an optimal alignment, preferring
        // to advance through the shown text first so the earliest shown word
        // that can take part in the alignment is the one chosen.
        int i = 0;
        int j = 0;
        while (i < n && j < m) {
            if (!pn[i].isEmpty() && pn[i] == nn[j]) {
                break;
            }
            if (lcs[i + 1][j] >= lcs[i][j + 1]) {
                ++i;
            } else {
                ++j;
            }
        }
        const int keep = j <= 1 ? std::max(0, i - j) : 0;
        if (keep == 0) {
            return next.trimmed();
        }
        return pw.mid(0, keep).join(QLatin1Char(' ')) + QLatin1Char(' ') + next.trimmed();
    }

    if (m * 2 < n) {
        // Much shorter and unaligned: the start was dropped. Append only the
        // words that do not repeat the shown text's tail.
        constexpr int kMaxOverlapWords = 12;
        const int cap = std::min({kMaxOverlapWords, n, m});
        int best = 0;
        for (int k = 1; k <= cap; ++k) {
            bool match = true;
            for (int j = 0; j < k; ++j) {
                const QString& p = pn[n - k + j];
                const QString& q = nn[j];
                if (p.isEmpty() || q.isEmpty() || p != q) {
                    match = false;
                    break;
                }
            }
            if (match) best = k;
        }
        const QString tail = nw.mid(best).join(QLatin1Char(' '));
        return tail.isEmpty() ? prev.trimmed() : prev.trimmed() + QLatin1Char(' ') + tail;
    }
    if (unalignedReplace != nullptr) {
        *unalignedReplace = true;
    }
    return next.trimmed();
}

} // namespace AetherSDR
