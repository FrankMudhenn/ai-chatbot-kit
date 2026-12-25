"""Langzeitgedächtnis: kurze Notizen, die Claude selbst anlegt und löscht.

Gespeichert in memory.json neben dem Server (nicht im Repo). Enthält persönliche
Angaben über den Nutzer, nur so viel, wie er dem Assistenten zu merken gibt.
"""

import json
import logging
import threading
import time
from pathlib import Path

log = logging.getLogger("sprachassistent.memory")

MAX_NOTES = 200
MAX_NOTE_CHARS = 300

TOOLS = [
    {
        "name": "merken",
        "description": (
            "Speichert eine kurze Notiz dauerhaft im Gedächtnis, etwa eine Vorliebe, einen Namen, "
            "eine Gewohnheit oder etwas, worum der Nutzer ausdrücklich bittet. Eine Notiz pro Fakt, "
            "in einem kurzen deutschen Satz in der dritten Person. Keine Passwörter, Zugangsdaten "
            "oder Gesundheitsdaten."
        ),
        "input_schema": {
            "type": "object",
            "properties": {"notiz": {"type": "string", "description": "Der Fakt, höchstens ein Satz."}},
            "required": ["notiz"],
        },
        "eager_input_streaming": True,
    },
    {
        "name": "vergessen",
        "description": "Löscht eine gespeicherte Notiz anhand ihrer Nummer, wenn sie falsch oder veraltet ist oder der Nutzer es wünscht.",
        "input_schema": {
            "type": "object",
            "properties": {"nummer": {"type": "integer", "description": "Nummer der Notiz"}},
            "required": ["nummer"],
        },
        "eager_input_streaming": True,
    },
]


class Memory:
    def __init__(self, path: Path) -> None:
        self._path = path
        self._lock = threading.Lock()
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            self._notes = data.get("notes", [])
            self._next = data.get("next", len(self._notes) + 1)
        except (OSError, ValueError):
            self._notes, self._next = [], 1

    def as_text(self) -> str:
        """Notizen für den Systemtext, zu Beginn eines Gesprächs."""
        with self._lock:
            if not self._notes:
                return "Dein Notizbuch ist noch leer."
            lines = [f"Nr. {n['nr']} ({n['datum']}): {n['text']}" for n in self._notes]
        return "Deine Notizen über den Nutzer, aus früheren Gesprächen:\n" + "\n".join(lines)

    def run_tool(self, name: str, args: object) -> tuple[str, bool]:
        """Führt ein Werkzeug aus. Liefert (Ergebnistext, is_error). Prüft die Eingabe selbst,
        weil eager_input_streaming die Prüfung durch die API abschaltet."""
        if not isinstance(args, dict):
            return "Ungültige Eingabe.", True
        if name == "merken":
            text = args.get("notiz")
            if not isinstance(text, str) or not text.strip():
                return "Feld 'notiz' fehlt oder ist leer.", True
            text = " ".join(text.split())[:MAX_NOTE_CHARS]
            with self._lock:
                if len(self._notes) >= MAX_NOTES:
                    return f"Notizbuch voll ({MAX_NOTES}). Erst eine alte Notiz vergessen.", True
                nr = self._next
                self._next += 1
                self._notes.append({"nr": nr, "datum": time.strftime("%Y-%m-%d"), "text": text})
                self._save()
            log.info("Notiz %d gespeichert (%d Zeichen)", nr, len(text))
            return f"Gespeichert als Notiz Nr. {nr}.", False
        if name == "vergessen":
            nr = args.get("nummer")
            if not isinstance(nr, int) or isinstance(nr, bool):
                return "Feld 'nummer' fehlt oder ist keine Zahl.", True
            with self._lock:
                before = len(self._notes)
                self._notes = [n for n in self._notes if n["nr"] != nr]
                if len(self._notes) == before:
                    return f"Keine Notiz Nr. {nr} vorhanden.", True
                self._save()
            log.info("Notiz %d gelöscht", nr)
            return f"Notiz Nr. {nr} gelöscht.", False
        return f"Unbekanntes Werkzeug {name}.", True

    def _save(self) -> None:
        tmp = self._path.with_suffix(".tmp")
        tmp.write_text(json.dumps({"next": self._next, "notes": self._notes}, ensure_ascii=False, indent=1),
                       encoding="utf-8")
        tmp.chmod(0o600)
        tmp.replace(self._path)
