"""Antworten des Sprachmodells hinter einer austauschbaren Schnittstelle."""

import logging
import os
import time
from collections.abc import AsyncIterator
from typing import Protocol

from anthropic import AsyncAnthropic

from memory import TOOLS as MEMORY_TOOLS, Memory

log = logging.getLogger("sprachassistent.llm")

MAX_TURNS = int(os.environ.get("HISTORY_MAX_TURNS", "100"))          # ältere Wortwechsel fallen vorne heraus
HISTORY_TTL_SECONDS = float(os.environ.get("HISTORY_HOURS", "6")) * 3600   # danach beginnt ein neues Gespräch
MAX_TOOL_ROUNDS = 5
WEB_SEARCH = os.environ.get("WEB_SEARCH", "1") == "1"

# Websuche als Server-Werkzeug der Claude-API. Schutz gegen eingeschleuste Anweisungen
# aus Suchergebnissen: Sobald in einem Wortwechsel gesucht wurde, führt der Server keine
# eigenen Werkzeuge mehr aus (kein Schalten, keine Musik, keine Notizen). Der Nutzer muss
# den Befehl in einem neuen Wortwechsel noch einmal sagen.
WEB_SEARCH_TOOL = {
    "type": "web_search_20260318",
    "name": "web_search",
    "max_uses": 3,
    "user_location": {"type": "approximate", "country": "DE", "timezone": "Europe/Berlin"},
    "response_inclusion": "excluded",
}
SERVER_BLOCK_TYPES = {"server_tool_use", "web_search_tool_result", "code_execution_tool_result",
                      "bash_code_execution_tool_result", "text_editor_code_execution_tool_result"}
BLOCKED_AFTER_SEARCH = (
    "Abgelehnt: In diesem Wortwechsel wurde im Internet gesucht. Danach führt der Server "
    "keine Aktionen aus. Sag dem Nutzer, er soll den Befehl noch einmal sagen."
)


class Responder(Protocol):
    def reply(self, user_text: str, turn=None) -> AsyncIterator[str]:
        """Liefert die Antwort als Textstücke, sobald sie entstehen."""
        ...


class ClaudeResponder:
    """Ein Gespräch mit Claude. Eine Instanz je Gerät, überdauert Verbindungsabbrüche."""

    def __init__(self, client: AsyncAnthropic, persona: str, memory: Memory, home=None, device: str = "") -> None:
        self._client = client
        self._persona = persona
        self._memory = memory
        self._home = home                              # ha.HomeAssistant oder None
        self._player = home.default_for(device) if home else None   # Standard-Player dieses Geräts
        self._tools = MEMORY_TOOLS + (home.tools(self._player) if home else []) + ([WEB_SEARCH_TOOL] if WEB_SEARCH else [])
        self._model = os.environ.get("CLAUDE_MODEL", "claude-sonnet-5-6")
        self._messages: list[dict] = []
        self._system: list[dict] = []
        self._last_activity = 0.0

    def _start_conversation_if_needed(self) -> None:
        # Systemtext und Werkzeuge bleiben während eines Gesprächs unverändert: Die API prüft,
        # dass der Anfang des Gesprächs gleich bleibt (Thinking-Blöcke), und der Cache dankt es.
        # Neue Notizen kommen deshalb erst mit dem nächsten Gespräch in den Systemtext.
        if self._messages and time.monotonic() - self._last_activity <= HISTORY_TTL_SECONDS:
            return
        self._messages.clear()
        self._system = [
            {"type": "text", "text": self._persona},
            {"type": "text", "text": self._memory.as_text()},
        ]
        log.info("Neues Gespräch")

    def _trim(self) -> None:
        # Nur von vorne kürzen, und nur an einer Grenze, an der eine Nutzerfrage (Text) beginnt,
        # damit kein Werkzeugaufruf ohne Ergebnis übrig bleibt.
        while self._count_turns() > MAX_TURNS:
            for i in range(1, len(self._messages)):
                m = self._messages[i]
                if m["role"] == "user" and isinstance(m["content"], str):
                    del self._messages[:i]
                    break
            else:
                break

    def _count_turns(self) -> int:
        return sum(1 for m in self._messages if m["role"] == "user" and isinstance(m["content"], str))

    @staticmethod
    def _content_for_history(content: list) -> list:
        """Nach einem Modellwechsel mitten in der Antwort (fallback-Block) gehören
        Thinking- und Tool-Blöcke vor dem letzten fallback-Block nicht zurück."""
        last_fb = max((i for i, b in enumerate(content) if b.type == "fallback"), default=-1)
        if last_fb < 0:
            return content
        drop = {"thinking", "redacted_thinking", "tool_use"}
        return [b for i, b in enumerate(content) if i >= last_fb or b.type not in drop]

    async def reply(self, user_text: str, turn=None) -> AsyncIterator[str]:
        self._start_conversation_if_needed()
        self._trim()
        mark = len(self._messages)
        # Uhrzeit vor jede Frage: so weiß Claude immer, wann es ist, ohne den Systemtext zu ändern
        self._messages.append({"role": "user", "content": f"[{_now_text()}] {user_text}"})
        done = False
        try:
            async for text in self._run(turn):
                yield text
            done = True
        except _Rollback:
            pass
        finally:
            if not done:
                # Abgebrochen, abgelehnt oder Fehler: alles seit der Frage wieder entfernen,
                # die Historie bleibt so "nur angehängt".
                del self._messages[mark:]
            self._last_activity = time.monotonic()

    async def _run(self, turn) -> AsyncIterator[str]:
        t0 = time.monotonic()
        first = None
        searched = False                              # wurde in diesem Wortwechsel im Internet gesucht?
        for _ in range(MAX_TOOL_ROUNDS):
            async with self._client.beta.messages.stream(
                model=self._model,
                max_tokens=2048,
                system=self._system,
                messages=self._messages,
                tools=self._tools,
                output_config={"effort": "low"},      # kurze Alltagsantworten, schnell
                cache_control={"type": "ephemeral"},  # Verlauf zwischen den Wortwechseln cachen
                betas=["server-side-fallback-2026-07-01"],
                fallbacks="default",                  # bei einer Ablehnung übernimmt ein anderes Modell
            ) as stream:
                async for text in stream.text_stream:
                    if first is None:
                        first = time.monotonic() - t0
                    yield text
                msg = await stream.get_final_message()

            if turn is not None:
                u = msg.usage
                turn.add(msg.model, input=u.input_tokens, output=u.output_tokens,
                         cache_read=u.cache_read_input_tokens or 0,
                         cache_write=u.cache_creation_input_tokens or 0)
                searches = getattr(getattr(u, "server_tool_use", None), "web_search_requests", 0) or 0
                if searches:
                    turn.add("web-search", requests=searches)

            if msg.stop_reason == "refusal":
                log.warning("Claude hat abgelehnt")
                yield " Dazu sage ich lieber nichts."
                raise _Rollback()
            if msg.stop_reason != "tool_use" and any(b.type == "tool_use" for b in msg.content):
                log.warning("Werkzeugaufruf ohne stop_reason tool_use (%s), verworfen", msg.stop_reason)
                raise _Rollback()                     # z. B. bei max_tokens abgeschnitten
            if any(b.type in SERVER_BLOCK_TYPES for b in msg.content):
                if not searched:
                    log.info("Websuche in diesem Wortwechsel, eigene Werkzeuge gesperrt")
                searched = True
            content = self._content_for_history(msg.content)
            self._messages.append({"role": "assistant", "content": content})

            if msg.stop_reason == "pause_turn":
                continue                              # Suche läuft noch: unverändert weiterschicken

            if msg.stop_reason != "tool_use":
                log.info("Claude %s: erstes Wort nach %.2f s, fertig nach %.2f s (%s)",
                         msg.model, first or 0.0, time.monotonic() - t0, msg.stop_reason)
                return

            results = []
            for block in msg.content:
                if block.type == "tool_use":
                    if searched:
                        log.warning("Werkzeug %s nach Websuche abgelehnt", block.name)
                        result, is_error = BLOCKED_AFTER_SEARCH, True
                    elif self._home and self._home.handles(block.name):
                        result, is_error = await self._home.run_tool(block.name, block.input, self._player)
                    else:
                        result, is_error = self._memory.run_tool(block.name, block.input)
                    results.append({"type": "tool_result", "tool_use_id": block.id,
                                    "content": result, "is_error": is_error})
            self._messages.append({"role": "user", "content": results})
            yield " "                                 # Satzgrenze zwischen Text vor und nach dem Werkzeug
        log.warning("Zu viele Werkzeugrunden, abgebrochen")
        raise _Rollback()


WEEKDAYS = ["Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag", "Sonntag"]
MONTHS = ["Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August",
          "September", "Oktober", "November", "Dezember"]


def _now_text() -> str:
    """Ortszeit des Servers (Zeitzone über TZ oder das System), z. B. 'Freitag, 25. Dezember 2026, 05:50 Uhr'."""
    t = time.localtime()
    return f"{WEEKDAYS[t.tm_wday]}, {t.tm_mday}. {MONTHS[t.tm_mon - 1]} {t.tm_year}, {t.tm_hour:02d}:{t.tm_min:02d} Uhr"


class _Rollback(Exception):
    """Antwort nicht in die Historie übernehmen (Ablehnung, Endlosschleife)."""
