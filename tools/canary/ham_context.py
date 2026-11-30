"""Conservative ham-radio candidate scoring and transcript normalization."""

from __future__ import annotations

from collections import deque
import re


_SPOKEN_CQ = re.compile(r"\b(?:see|sea)\s+(?:queue|cue|you)\b", re.IGNORECASE)
_SPELLED_QCODE = re.compile(r"\bQ\s+(R\s+Z|S\s+L|T\s+H|S\s+B)\b", re.IGNORECASE)
_HAM_TERMS = re.compile(
    r"\b(?:CQ|QRZ|QSL|QTH|QSB|QRM|QRN|QSY|QSO|RST|DX|contest|calling|"
    r"portable|mobile|kilohertz|megahertz|upper sideband|lower sideband)\b",
    re.IGNORECASE,
)
_TEST_CONTEXT = re.compile(r"\b(?:CQ|contest|testing|test|one two|radio check)\b", re.IGNORECASE)
_KNOWN_HALLUCINATIONS = re.compile(
    r"^(?:thanks for watching|thank you for watching|please subscribe|"
    r"subtitles by|copyright .*)[.! ]*$",
    re.IGNORECASE,
)


def normalize_ham_phrases(text: str, test_context: bool = False) -> str:
    result = _SPOKEN_CQ.sub("CQ", text)

    def compact_qcode(match: re.Match[str]) -> str:
        return "Q" + re.sub(r"\s+", "", match.group(1)).upper()

    result = _SPELLED_QCODE.sub(compact_qcode, result)
    # This acoustic confusion is too broad to correct globally. It becomes safe
    # only during an already-established test/contest exchange.
    if test_context:
        result = re.sub(r"\bthank you(?:,? thank you)?\b", "test", result,
                        flags=re.IGNORECASE)
    return re.sub(r"\s+([,.!?;:])", r"\1", result).strip()


def reject_hallucination(text: str) -> str:
    if _KNOWN_HALLUCINATIONS.match(text.strip()):
        return ""
    words = re.findall(r"[\w']+", text.lower())
    if len(words) >= 8:
        # Reject degenerate loops such as "it's done" repeated for an entire
        # segment, while leaving normal repeated calls/exchanges intact.
        for width in range(1, min(5, len(words) // 3 + 1)):
            chunks = [tuple(words[i:i + width]) for i in range(0, len(words) - width + 1, width)]
            if chunks and max(chunks.count(chunk) for chunk in set(chunks)) * width >= len(words) * 0.65:
                return ""
    return text


class HamTranscriptContext:
    def __init__(self, history_size: int = 8) -> None:
        self._history: deque[str] = deque(maxlen=history_size)

    def _test_context(self) -> bool:
        return bool(_TEST_CONTEXT.search(" ".join(self._history)))

    def choose(self, candidates: list[str], acoustic_scores: list[float]) -> tuple[str, str]:
        if not candidates:
            return "", ""
        test_context = self._test_context()
        best_index = 0
        best_score = float("-inf")
        normalized: list[str] = []
        for index, candidate in enumerate(candidates):
            cleaned = normalize_ham_phrases(candidate, test_context)
            normalized.append(cleaned)
            acoustic = acoustic_scores[index] if index < len(acoustic_scores) else 0.0
            ham_hits = len(_HAM_TERMS.findall(cleaned))
            score = acoustic + min(ham_hits, 3) * 0.12
            if test_context and re.search(r"\btest(?:ing)?\b", cleaned, re.IGNORECASE):
                score += 0.10
            if score > best_score:
                best_score = score
                best_index = index
        selected = reject_hallucination(normalized[best_index])
        if selected:
            self._history.append(selected)
        return selected, candidates[best_index]
