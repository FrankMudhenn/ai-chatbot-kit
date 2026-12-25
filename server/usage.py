"""Zählt die Tokens von Claude und Gemini und schätzt die Kosten.

Je Wortwechsel eine Zeile im Log, dazu eine Tagessumme. Die Summen stehen in
usage.json neben dem Server (nur Zahlen, keine Inhalte) und überstehen einen Neustart.
"""

import json
import logging
import time
from collections import defaultdict
from pathlib import Path

log = logging.getLogger("sprachassistent.usage")

# USD je 1 Mio. Tokens. Quellen, Stand 2026-12-25:
# Claude: platform.claude.com/docs/en/about-claude/pricing
# Gemini: aistudio.google.com/docs/pricing (gilt laut Google bis 31.12.2026, Preise ab 2027 eintragen)
PRICES = {
    "claude-sonnet-5-6": {"input": 2.00, "cache_write": 2.50, "cache_read": 0.10, "output": 10.00},
    "claude-haiku-5-5": {"input": 0.10, "cache_write": 0.125, "cache_read": 0.01, "output": 0.50},
    "gemini-3.8-flash-lite-tts": {"input": 0.50, "output": 6.00},
    "gemini-3.8-flash-tts": {"input": 0.50, "output": 9.00},
    "gemini-2.5-flash-preview-tts": {"input": 0.50, "output": 10.00},
    "web-search": {"requests": 10_000.00},   # 10 USD je 1000 Suchen, also je 1 Mio. 10.000 USD
}

FIELDS = ("input", "cache_write", "cache_read", "output", "requests")


def cost(model: str, tokens: dict) -> float | None:
    price = PRICES.get(model)
    if price is None:
        return None
    return sum(tokens.get(k, 0) * price.get(k, 0.0) for k in FIELDS) / 1_000_000


class Turn:
    """Sammelt die Tokens eines Wortwechsels."""

    def __init__(self) -> None:
        self.by_model: dict[str, dict] = defaultdict(lambda: dict.fromkeys(FIELDS, 0))

    def add(self, model: str, **tokens: int) -> None:
        entry = self.by_model[model]
        for k, v in tokens.items():
            entry[k] += int(v or 0)


class UsageLog:
    def __init__(self, path: Path) -> None:
        self._path = path
        try:
            self._days = json.loads(path.read_text())
        except (OSError, ValueError):
            self._days = {}

    def record(self, turn: Turn) -> None:
        if not turn.by_model:
            return
        day = time.strftime("%Y-%m-%d")
        today = self._days.setdefault(day, {"turns": 0, "usd": 0.0, "models": {}})
        today["turns"] += 1
        parts = []
        turn_usd = 0.0
        for model, tokens in turn.by_model.items():
            c = cost(model, tokens) or 0.0
            turn_usd += c
            m = today["models"].setdefault(model, dict.fromkeys(FIELDS, 0))
            for k in FIELDS:
                m[k] = m.get(k, 0) + tokens[k]   # ältere Einträge kennen nicht alle Felder
            detail = "/".join(f"{k} {tokens[k]}" for k in FIELDS if tokens[k])
            parts.append(f"{model}: {detail}")
        today["usd"] += turn_usd
        log.info("Tokens: %s | ca. %.2f Cent | heute %d Wortwechsel, ca. %.1f Cent",
                 "; ".join(parts), turn_usd * 100, today["turns"], today["usd"] * 100)
        self._save()

    def usd_today(self, prefix: str) -> float:
        """Kosten von heute (Ortszeit) für alle Modelle, deren Name mit prefix beginnt."""
        today = self._days.get(time.strftime("%Y-%m-%d"), {})
        return sum(cost(m, t) or 0.0 for m, t in today.get("models", {}).items() if m.startswith(prefix))

    def _save(self) -> None:
        tmp = self._path.with_suffix(".tmp")
        tmp.write_text(json.dumps(self._days, indent=1, sort_keys=True))
        tmp.replace(self._path)
