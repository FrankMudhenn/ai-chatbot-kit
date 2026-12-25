"""Text für die Sprachausgabe: in Sätze zerlegen und von Markdown befreien."""

import re

_SENTENCE_END = re.compile(r"([.!?…]+[\"'»“)]*)(\s+)")
_MARKDOWN = re.compile(r"[*_#`>|~]+")
MIN_SENTENCE_CHARS = 12      # sehr kurze Stücke an den nächsten Satz hängen ("Dr.", "Ja.")


def clean(text: str) -> str:
    text = _MARKDOWN.sub("", text)
    text = re.sub(r"^\s*[-•]\s+", "", text, flags=re.MULTILINE)
    return re.sub(r"\s+", " ", text).strip()


class SentenceSplitter:
    """Nimmt gestreamte Textstücke an und gibt vollständige Sätze heraus."""

    def __init__(self) -> None:
        self._buf = ""

    def feed(self, chunk: str) -> list[str]:
        self._buf += chunk
        out = []
        start = 0
        for m in _SENTENCE_END.finditer(self._buf):
            candidate = self._buf[start:m.end(1)]
            if len(candidate.strip()) >= MIN_SENTENCE_CHARS:
                out.append(candidate)
                start = m.end()
        self._buf = self._buf[start:]
        # Zeilenumbrüche beenden ebenfalls einen Satz
        while "\n" in self._buf:
            line, self._buf = self._buf.split("\n", 1)
            if line.strip():
                out.append(line)
        return [s for s in (clean(x) for x in out) if s]

    def flush(self) -> list[str]:
        rest = clean(self._buf)
        self._buf = ""
        return [rest] if rest else []
