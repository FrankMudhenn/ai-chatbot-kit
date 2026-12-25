"""Antworten des Sprachmodells hinter einer austauschbaren Schnittstelle."""

import logging
import os
import time
from collections.abc import AsyncIterator
from typing import Protocol

from anthropic import AsyncAnthropic

log = logging.getLogger("sprachassistent.llm")

MAX_TURNS = 20               # ältere Wortwechsel fallen vorne heraus
HISTORY_TTL_SECONDS = 300    # nach 5 Minuten Pause beginnt ein neues Gespräch


class Responder(Protocol):
    def reply(self, user_text: str, turn=None) -> AsyncIterator[str]:
        """Liefert die Antwort als Textstücke, sobald sie entstehen."""
        ...


class ClaudeResponder:
    """Ein Gespräch mit Claude. Eine Instanz je Gerät/Verbindung."""

    def __init__(self, client: AsyncAnthropic, system_prompt: str) -> None:
        self._client = client
        self._system = system_prompt
        self._model = os.environ.get("CLAUDE_MODEL", "claude-sonnet-5-6")
        self._messages: list[dict] = []
        self._last_activity = 0.0

    def _prepare_history(self, user_text: str) -> None:
        if time.monotonic() - self._last_activity > HISTORY_TTL_SECONDS:
            self._messages.clear()
        # Nur von vorne kürzen und immer paarweise, damit die Historie sonst
        # unverändert bleibt (Voraussetzung für Thinking-Blöcke und Cache).
        while len(self._messages) >= 2 * MAX_TURNS:
            del self._messages[:2]
        self._messages.append({"role": "user", "content": user_text})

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
        self._prepare_history(user_text)
        answered = False
        try:
            async for text in self._stream(turn):
                yield text
            answered = True
        finally:
            # Abgebrochen (Unterbrechung, Fehler) oder abgelehnt: Die Frage ohne
            # Antwort wieder entfernen, sonst stehen zwei Nutzernachrichten hintereinander.
            if not answered or self._messages[-1]["role"] == "user":
                if self._messages and self._messages[-1]["role"] == "user":
                    self._messages.pop()

    async def _stream(self, turn) -> AsyncIterator[str]:
        t0 = time.monotonic()
        first = None
        async with self._client.beta.messages.stream(
            model=self._model,
            max_tokens=1024,
            system=self._system,
            messages=self._messages,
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
        self._last_activity = time.monotonic()
        if msg.stop_reason == "refusal":
            log.warning("Claude hat abgelehnt")
            yield " Dazu sage ich lieber nichts."
            return
        self._messages.append({"role": "assistant", "content": self._content_for_history(msg.content)})
        log.info("Claude %s: erstes Wort nach %.2f s, fertig nach %.2f s, %d/%d Tokens (Cache gelesen %d)",
                 msg.model, first or 0.0, time.monotonic() - t0, msg.usage.input_tokens,
                 msg.usage.output_tokens, msg.usage.cache_read_input_tokens or 0)
