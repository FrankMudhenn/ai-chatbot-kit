"""Sprachausgabe. Alle Varianten liefern PCM 16 Bit mono 16 kHz als Stücke.

- GeminiSynthesizer: Cloud (Google Gemini TTS), gestreamt. Nur der Antworttext
  verlässt das Heimnetz, kein Ton.
- PiperSynthesizer: lokal, als Rückfall.
"""

import asyncio
import base64
import re
import time
import json
import logging
import os
from collections.abc import AsyncIterator
from pathlib import Path
from typing import Protocol

import httpx2
import numpy as np

log = logging.getLogger("sprachassistent.tts")

TARGET_RATE = 16000


class Synthesizer(Protocol):
    def stream(self, text: str, turn=None) -> AsyncIterator[bytes]:
        """turn: optional usage.Turn, in den die verbrauchten Tokens eingetragen werden."""
        ...


class Resampler24to16:
    """24 kHz -> 16 kHz mit Tiefpass (hoch um 2, filtern, runter um 3).
    Behält den Zustand zwischen den Stücken, damit an den Grenzen nichts knackt."""

    TAPS = 63

    def __init__(self) -> None:
        n = np.arange(self.TAPS) - (self.TAPS - 1) / 2
        fc = 7600 / 48000                              # Grenzfrequenz bezogen auf 48 kHz
        h = 2 * fc * np.sinc(2 * fc * n) * np.blackman(self.TAPS)
        self._h = (h / h.sum() * 2).astype(np.float32)  # *2 gleicht das Auffüllen mit Nullen aus
        self._hist = np.zeros(self.TAPS - 1, dtype=np.float32)
        self._phase = 0
        self._odd = b""

    def process(self, pcm: bytes) -> bytes:
        pcm = self._odd + pcm
        cut = len(pcm) - (len(pcm) % 2)
        pcm, self._odd = pcm[:cut], pcm[cut:]
        if not pcm:
            return b""
        x = np.frombuffer(pcm, dtype=np.int16).astype(np.float32)
        up = np.zeros(2 * len(x), dtype=np.float32)
        up[::2] = x
        buf = np.concatenate([self._hist, up])
        y = np.convolve(buf, self._h, mode="valid")
        self._hist = buf[-(self.TAPS - 1):]
        out = y[self._phase::3]
        self._phase = (self._phase - len(y)) % 3
        return np.clip(out, -32768, 32767).astype(np.int16).tobytes()


MAX_BLOCK_SECONDS = 1800


class RateLimited(RuntimeError):
    """Kontingent ausgeschöpft (HTTP 429). retry_after: Sekunden bis zur Freigabe."""

    def __init__(self, message: str, retry_after: float) -> None:
        super().__init__(message)
        self.retry_after = retry_after


def _retry_after(detail: str) -> float:
    # Google schreibt z. B. "Please retry in 4h8m47s"
    m = re.search(r"retry in (?:(\d+)h)?(?:(\d+)m)?(?:([\d.]+)s)?", detail)
    if not m or not any(m.groups()):
        return 3600.0
    h, mi, se = (float(x) if x else 0.0 for x in m.groups())
    return h * 3600 + mi * 60 + se


class GeminiSynthesizer:
    URL = "https://generativelanguage.googleapis.com/v1beta/interactions"
    SOURCE_RATE = 24000          # 16000 lehnt die API ab (am 2026-12-25 geprüft)

    def __init__(self, model: str) -> None:
        self._key = os.environ["GEMINI_API_KEY"]
        self._model = model
        self._voice = os.environ.get("GEMINI_VOICE", "Charon")
        self._style = os.environ.get("GEMINI_TTS_STYLE", "")
        self._client = httpx2.AsyncClient(timeout=httpx2.Timeout(30.0, connect=5.0))
        log.info("Gemini-TTS: %s, Stimme %s", self._model, self._voice)

    async def stream(self, text: str, turn=None) -> AsyncIterator[bytes]:
        item = {"type": "text", "text": text}
        if self._style:
            item["annotations"] = [{"type": "speech_metadata", "style": self._style}]
        body = {
            "model": self._model,
            "input": [{"type": "user_input", "content": [item]}],
            "response_format": {"type": "audio"},
            "generation_config": {"speech_config": [{"voice": self._voice}]},
            "stream": True,
        }
        # Die 3.8-Modelle brauchen den Typ ausdrücklich, ältere lehnen ihn ab und liefern
        # ohne Angabe ohnehin audio/l16 mit 24 kHz (geprüft am 2026-12-25)
        if self._model.startswith("gemini-3.8"):
            body["response_format"]["mime_type"] = "audio/l16"
        headers = {"x-goog-api-key": self._key, "Content-Type": "application/json"}
        resampler = Resampler24to16()
        async with self._client.stream("POST", self.URL, headers=headers, json=body) as r:
            if r.status_code != 200:
                detail = (await r.aread())[:400].decode(errors="replace")
                if r.status_code == 429:
                    log.warning("%s: HTTP 429: %s", self._model, " ".join(detail.split())[:300])
                    raise RateLimited(f"{self._model}: Kontingent ausgeschöpft", _retry_after(detail))
                raise RuntimeError(f"Gemini-TTS {self._model} HTTP {r.status_code}: {detail[:200]}")
            async for line in r.aiter_lines():
                if not line.startswith("data:"):
                    continue
                payload = line[5:].strip()
                if payload == "[DONE]":
                    break
                try:
                    ev = json.loads(payload)
                except json.JSONDecodeError:
                    continue
                delta = ev.get("delta") or {}
                if ev.get("event_type") == "step.delta" and delta.get("type") == "audio" and delta.get("data"):
                    mime = delta.get("mime_type", "audio/l16")
                    if not mime.startswith("audio/l16") or delta.get("sample_rate", 24000) != 24000:
                        raise RuntimeError(f"Gemini-TTS {self._model}: unerwartetes Format {mime} {delta.get('sample_rate')}")
                    out = resampler.process(base64.b64decode(delta["data"]))
                    if out:
                        yield out
                elif ev.get("event_type") == "interaction.completed" and turn is not None:
                    u = (ev.get("interaction") or {}).get("usage") or {}
                    turn.add(self._model, input=u.get("total_input_tokens", 0),
                             cache_read=u.get("total_cached_tokens", 0),
                             output=u.get("total_output_tokens", 0))
                elif ev.get("event_type") == "error" or "error" in ev:
                    raise RuntimeError(f"Gemini-TTS meldet Fehler: {str(ev)[:300]}")


class PiperSynthesizer:
    def __init__(self, model_dir: Path) -> None:
        from piper_tts import PiperVoice          # GPL-3.0, nur als Abhängigkeit
        name = os.environ.get("PIPER_VOICE", "de_DE-thorsten-low")
        path = model_dir / f"{name}.onnx"
        if not path.exists():
            raise SystemExit(f"Stimme fehlt: {path}. Erst ./download_models.sh ausführen.")
        self._voice = PiperVoice.load(path)
        self._lock = asyncio.Lock()
        log.info("Piper-Stimme %s geladen", name)

    def _synthesize(self, text: str) -> bytes:
        parts = []
        for chunk in self._voice.synthesize(text):
            samples = np.frombuffer(chunk.audio_int16_bytes, dtype=np.int16)
            if chunk.sample_rate != TARGET_RATE:
                n = int(len(samples) * TARGET_RATE / chunk.sample_rate)
                samples = np.interp(np.linspace(0, len(samples), n, endpoint=False),
                                    np.arange(len(samples)), samples).astype(np.int16)
            parts.append(samples)
        return np.concatenate(parts).tobytes() if parts else b""

    async def stream(self, text: str, turn=None) -> AsyncIterator[bytes]:
        async with self._lock:
            pcm = await asyncio.to_thread(self._synthesize, text)
        if pcm:
            yield pcm


class ChainSynthesizer:
    """Probiert die Varianten der Reihe nach, solange von diesem Satz noch kein Ton
    gesendet wurde. Eine Variante mit ausgeschöpftem Kontingent wird übersprungen,
    bis der Anbieter sie wieder freigibt."""

    def __init__(self, synths: list[tuple[str, Synthesizer]]) -> None:
        self._synths = synths
        self._blocked_until = [0.0] * len(synths)
        self._over_budget = lambda: False
        self._budget_logged = ""

    def set_budget(self, over_budget) -> None:
        """over_budget(): True, wenn das Tagesbudget für bezahlte Sprachausgabe verbraucht ist.
        Dann spricht nur noch das letzte (lokale) Glied der Kette."""
        self._over_budget = over_budget

    async def stream(self, text: str, turn=None) -> AsyncIterator[bytes]:
        last_error: Exception | None = None
        over = self._over_budget()
        if over and self._budget_logged != time.strftime("%Y-%m-%d"):
            self._budget_logged = time.strftime("%Y-%m-%d")
            log.warning("Tagesbudget für die Sprachausgabe verbraucht, bis Mitternacht nur lokal")
        for i, (name, synth) in enumerate(self._synths):
            if over and i < len(self._synths) - 1:
                continue
            if time.monotonic() < self._blocked_until[i]:
                continue
            started = False
            try:
                async for chunk in synth.stream(text, turn):
                    started = True
                    yield chunk
                return
            except asyncio.CancelledError:
                raise
            except RateLimited as e:
                # Googles Wartezeit stimmt nicht immer (Flash ging nach "3 h" schon nach 3 min
                # wieder), deshalb höchstens 30 min sperren und dann neu probieren
                wait = min(e.retry_after, MAX_BLOCK_SECONDS)
                self._blocked_until[i] = time.monotonic() + wait
                log.warning("%s gesperrt für %.0f min (Google nennt %.0f min), nehme die nächste Sprachausgabe", name, wait / 60, e.retry_after / 60)
                last_error = e
            except Exception as e:
                log.warning("Sprachausgabe %s fehlgeschlagen: %s", name, e)
                last_error = e
            if started:
                raise last_error
        raise last_error or RuntimeError("keine Sprachausgabe verfügbar")


def create(model_dir: Path) -> Synthesizer:
    piper = PiperSynthesizer(model_dir)
    if os.environ.get("TTS_ENGINE", "gemini") != "gemini" or not os.environ.get("GEMINI_API_KEY"):
        log.info("Sprachausgabe nur lokal mit Piper")
        return piper
    # Reihenfolge: zuerst das günstige Modell; jedes hat ein eigenes Tageskontingent
    models = os.environ.get("GEMINI_TTS_MODELS", "gemini-3.8-flash-lite-tts,gemini-3.8-flash-tts").split(",")
    chain = [(m.strip(), GeminiSynthesizer(m.strip())) for m in models if m.strip()]
    return ChainSynthesizer(chain + [("piper", piper)])
