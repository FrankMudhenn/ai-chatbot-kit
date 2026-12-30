"""Server des Sprachassistenten.

Ablauf je Wortwechsel: Ton vom Gerät -> Whisper -> Claude (gestreamt) ->
Piper, Satz für Satz -> Ton zum Gerät. Protokoll: docs/protocol.md

Konfiguration über Umgebungsvariablen (siehe .env.example).
"""

import asyncio
import hmac
import json
import logging
import os
import time
from http import HTTPStatus
from pathlib import Path

import anthropic
from websockets.asyncio.server import ServerConnection, serve
from websockets.exceptions import ConnectionClosed
from websockets.http11 import Request, Response

from firmware import Firmware
from llm import ClaudeResponder
from websockets.datastructures import Headers
from memory import Memory
import ha
import stt
from text import SentenceSplitter
import tts
from usage import Turn, UsageLog

log = logging.getLogger("sprachassistent")

BASE = Path(__file__).resolve().parent
DEVICE_TOKEN = os.environ.get("DEVICE_TOKEN", "")
HOST = os.environ.get("HOST", "0.0.0.0")
PORT = int(os.environ.get("PORT", "8765"))
LOG_TRANSCRIPTS = os.environ.get("LOG_TRANSCRIPTS", "0") == "1"   # nur zum Debuggen

BYTES_PER_SECOND = 16000 * 2
MAX_UTTERANCE_SECONDS = 30
CHUNK_BYTES = 640                 # 20 ms je Nachricht
SEGMENT_MAX_CHARS = 400           # so viel Text höchstens je Anfrage an die Sprachausgabe
MAX_AHEAD_SECONDS = 2.0           # höchstens so viel Ton vor der Echtzeit senden (Puffer im Gerät: 8 s)

PHRASE_NOT_UNDERSTOOD = "Ich habe nichts verstanden. Versuch es noch einmal."
PHRASE_ERROR = "Da hakt gerade etwas auf meiner Seite. Versuch es gleich noch einmal."



DEVICES_FILE = BASE / "devices.json"   # Namen der Geräte nach MAC-Adresse, nicht im Repo


def device_name(mac: object) -> str | None:
    """Namen aus devices.json, z. B. {"aa:bb:cc:dd:ee:ff": {"name": "Bad"}}.
    Bei jeder Anmeldung neu gelesen, damit Änderungen ohne Neustart wirken."""
    if not isinstance(mac, str) or not DEVICES_FILE.exists():
        return None
    try:
        entry = json.loads(DEVICES_FILE.read_text(encoding="utf-8")).get(mac.lower())
    except (OSError, ValueError, AttributeError) as e:
        log.warning("devices.json nicht lesbar: %s", e)
        return None
    name = entry.get("name") if isinstance(entry, dict) else None
    return name[:64] if isinstance(name, str) and name.strip() else None

class Engines:
    """Einmal geladene Modelle, von allen Verbindungen gemeinsam genutzt."""

    def __init__(self) -> None:
        self.stt = stt.create(BASE / "models")
        self.tts = tts.create(BASE / "models" / "piper")
        self.claude = anthropic.AsyncAnthropic()      # liest ANTHROPIC_API_KEY
        self.persona = (BASE / "persona.txt").read_text(encoding="utf-8").strip()
        self.memory = Memory(BASE / "memory.json")
        self.home = ha.create(BASE / "ha_allow.json")   # None ohne Home Assistant
        self.responders: dict[str, ClaudeResponder] = {}   # ein Gespräch je Gerät
        self.stt_lock = asyncio.Lock()                # eine Erkennung zur Zeit
        self.usage = UsageLog(BASE / "usage.json")
        # Obergrenze für bezahlte Sprachausgabe je Tag, danach spricht Piper
        limit = float(os.environ.get("TTS_DAILY_LIMIT_USD", "1.0"))
        if isinstance(self.tts, tts.ChainSynthesizer):
            self.tts.set_budget(lambda: self.usage.usd_today("gemini") >= limit)
            log.info("Tagesbudget Sprachausgabe: %.2f USD", limit)


ENGINES: Engines | None = None


BOARDS = ("lafvin", "ws154")             # Firmware je Board: firmware/<board>.bin
FIRMWARE = {b: Firmware(BASE / "firmware" / f"{b}.bin") for b in BOARDS}
LEGACY_BOARD = "lafvin"                 # Geräte ohne Board-Angabe und der alte Pfad /firmware.bin


def firmware_for_path(path: str) -> Firmware | None:
    if path == "/firmware.bin":
        return FIRMWARE[LEGACY_BOARD]
    for b in BOARDS:
        if path == f"/firmware/{b}.bin":
            return FIRMWARE[b]
    return None


def check_token(connection: ServerConnection, request: Request) -> Response | None:
    """Prüft das Bearer-Token schon beim Verbindungsaufbau. /ws: WebSocket,
    /firmware/<board>.bin: Image für das Update über WLAN (nur mit Token)."""
    fw = firmware_for_path(request.path)
    if request.path != "/ws" and fw is None:
        return connection.respond(HTTPStatus.NOT_FOUND, "Not found\n")
    auth = request.headers.get("Authorization", "")
    token = auth.removeprefix("Bearer ").strip() if auth.startswith("Bearer ") else ""
    if not DEVICE_TOKEN or not hmac.compare_digest(token.encode(), DEVICE_TOKEN.encode()):
        log.warning("Verbindung von %s abgelehnt: falsches Token", connection.remote_address[0])
        return connection.respond(HTTPStatus.UNAUTHORIZED, "Unauthorized\n")
    if fw is not None:
        data = fw.data()
        if not data:
            return connection.respond(HTTPStatus.NOT_FOUND, "No firmware\n")
        log.info("Firmware %s (%s) an %s", fw.version(), fw.path.name, connection.remote_address[0])
        headers = Headers({"Content-Type": "application/octet-stream", "Content-Length": str(len(data)),
                           "Connection": "close"})
        return Response(200, "OK", headers, data)
    return None


async def send_json(ws: ServerConnection, **msg) -> None:
    await ws.send(json.dumps(msg, ensure_ascii=False))


class Session:
    """Eine Verbindung zu einem Gerät."""

    def __init__(self, ws: ServerConnection, engines: Engines) -> None:
        self.ws = ws
        self.e = engines
        self.device = ws.remote_address[0]  # bis das Gerät seinen Namen meldet
        self.audio = bytearray()            # nur im Arbeitsspeicher, nie auf Platte
        self.task: asyncio.Task | None = None
        self.unduck_task: asyncio.Task | None = None
        self.source = "button"              # wie die laufende Aufnahme gestartet wurde

    def responder(self) -> ClaudeResponder:
        r = self.e.responders.get(self.device)
        if r is None:
            r = self.e.responders[self.device] = ClaudeResponder(self.e.claude, self.e.persona, self.e.memory, self.e.home,
                                                                     self.device)
        return r

    def duck(self) -> None:
        """Musik leiser, solange das Gerät zuhört und antwortet."""
        if self.unduck_task and not self.unduck_task.done():
            self.unduck_task.cancel()
        if self.e.home:
            asyncio.create_task(self.e.home.duck())

    def schedule_unduck(self, delay: float) -> None:
        if not self.e.home:
            return
        if self.unduck_task and not self.unduck_task.done():
            self.unduck_task.cancel()

        async def later():
            await asyncio.sleep(delay)
            await self.e.home.unduck()
        self.unduck_task = asyncio.create_task(later())

    def cancel_reply(self) -> None:
        if self.task and not self.task.done():
            log.info("Antwort abgebrochen")
            self.task.cancel()

    async def speak_fixed(self, text: str, turn: Turn | None = None) -> None:
        await send_json(self.ws, type="state", state="speaking")
        await self._send_paced(self.e.tts.stream(text, turn))
        await send_json(self.ws, type="audio_end")

    async def _send_paced(self, pcms) -> None:
        start = None              # Zeitpunkt des ersten Tons, nicht des Aufrufs
        sent = 0
        gaps = 0.0
        async for pcm in _aiter(pcms):
            if start is None:
                start = time.monotonic()
            for i in range(0, len(pcm), CHUNK_BYTES):
                ahead = sent / BYTES_PER_SECOND - (time.monotonic() - start)
                if ahead > MAX_AHEAD_SECONDS:
                    await asyncio.sleep(ahead - MAX_AHEAD_SECONDS)
                elif sent and ahead < -0.1:
                    # Der Puffer im Gerät (100 ms Vorlauf) ist leergelaufen: hörbare Lücke
                    gaps += -ahead
                    start += -ahead
                chunk = pcm[i:i + CHUNK_BYTES]
                await self.ws.send(chunk)
                sent += len(chunk)
        if gaps > 0.2:
            log.warning("Lücken im Ton: zusammen %.1f s", gaps)

    async def respond(self, pcm: bytes) -> None:
        t0 = time.monotonic()
        turn = Turn()
        try:
            await send_json(self.ws, type="state", state="thinking")
            async with self.e.stt_lock:
                text = await asyncio.to_thread(self.e.stt.transcribe, pcm)
            t_stt = time.monotonic() - t0
            log.info("Erkannt in %.2f s (%.1f s Ton): %s", t_stt, len(pcm) / BYTES_PER_SECOND,
                     text if LOG_TRANSCRIPTS else f"{len(text)} Zeichen")
            if not text:
                if self.source == "wake":
                    # vermutlich Fehlauslösung des Aktivierungsworts: still zurück in Bereitschaft
                    log.info("Nichts erkannt nach Aktivierungswort, keine Antwort")
                    await send_json(self.ws, type="audio_end")
                else:
                    await self.speak_fixed(PHRASE_NOT_UNDERSTOOD, turn)
                return
            await send_json(self.ws, type="transcript", text=text)

            sentences: asyncio.Queue[str | None] = asyncio.Queue()
            # Reihenfolge der Tonabschnitte; jeder Abschnitt hat eine eigene Queue,
            # die seine Sprachausgabe im Hintergrund schon füllt (Vorausladen).
            segments: asyncio.Queue[asyncio.Queue | None] = asyncio.Queue()
            fill_tasks: list[asyncio.Task] = []

            async def produce_text() -> None:
                splitter = SentenceSplitter()
                try:
                    async for piece in self.responder().reply(text, turn):
                        for s in splitter.feed(piece):
                            await sentences.put(s)
                    for s in splitter.flush():
                        await sentences.put(s)
                finally:
                    await sentences.put(None)

            async def fill(q: asyncio.Queue, segment_text: str) -> None:
                try:
                    async for pcm_out in self.e.tts.stream(segment_text, turn):
                        await q.put(pcm_out)
                except asyncio.CancelledError:
                    raise
                except Exception:
                    log.exception("Sprachausgabe für einen Abschnitt fehlgeschlagen")
                finally:
                    q.put_nowait(None)

            def start_segment(segment_text: str) -> None:
                q: asyncio.Queue = asyncio.Queue()
                fill_tasks.append(asyncio.create_task(fill(q, segment_text)))
                segments.put_nowait(q)

            async def schedule() -> None:
                # Der erste Satz sofort, damit die Antwort schnell beginnt. Der Rest
                # in möglichst großen Stücken: Jede Anfrage an die Sprachausgabe braucht
                # rund 2 s bis zum ersten Ton, viele kurze Stücke ergeben sonst Pausen.
                first = True
                pending: list[str] = []
                try:
                    while (s := await sentences.get()) is not None:
                        await send_json(self.ws, type="reply", text=s)   # für die Anzeige
                        if first:
                            start_segment(s)
                            first = False
                            continue
                        pending.append(s)
                        if sum(len(p) for p in pending) > SEGMENT_MAX_CHARS:
                            start_segment(" ".join(pending))
                            pending = []
                    if pending:
                        start_segment(" ".join(pending))
                finally:
                    segments.put_nowait(None)

            async def send_audio() -> None:
                first = True

                async def gen():
                    nonlocal first
                    while (q := await segments.get()) is not None:
                        while (chunk := await q.get()) is not None:
                            if first:
                                first = False
                                log.info("Erster Ton %.2f s nach Ende der Aufnahme", time.monotonic() - t0)
                                await send_json(self.ws, type="state", state="speaking")
                            yield chunk

                await self._send_paced(gen())

            try:
                await asyncio.gather(produce_text(), schedule(), send_audio())
            finally:
                for task in fill_tasks:
                    task.cancel()
            await send_json(self.ws, type="audio_end")
            log.info("Wortwechsel fertig nach %.2f s", time.monotonic() - t0)
        except asyncio.CancelledError:
            raise
        except ConnectionClosed:
            pass
        except Exception:
            log.exception("Fehler bei der Antwort")
            try:
                await send_json(self.ws, type="error", message="SERVERFEHLER")
                await self.speak_fixed(PHRASE_ERROR, turn)
            except Exception:
                await send_json(self.ws, type="audio_end")
        finally:
            if not (asyncio.current_task() and asyncio.current_task().cancelling()):
                # das Gerät spielt noch den Puffer ab (höchstens MAX_AHEAD_SECONDS voraus)
                self.schedule_unduck(MAX_AHEAD_SECONDS + 1.0)
            try:
                self.e.usage.record(turn)         # auch abgebrochene Antworten kosten Tokens
            except Exception:
                log.exception("Kostenabrechnung fehlgeschlagen")


async def _aiter(items):
    if hasattr(items, "__aiter__"):
        async for x in items:
            yield x
    else:
        for x in items:
            yield x


async def handle(ws: ServerConnection) -> None:
    peer = ws.remote_address[0]
    log.info("Gerät verbunden: %s", peer)
    session = Session(ws, ENGINES)
    await send_json(ws, type="hello", server="sprachassistent", version=2)
    try:
        async for msg in ws:
            if isinstance(msg, bytes):
                if len(session.audio) + len(msg) <= MAX_UTTERANCE_SECONDS * BYTES_PER_SECOND:
                    session.audio.extend(msg)
                continue
            try:
                data = json.loads(msg)
            except json.JSONDecodeError:
                log.warning("Ungültiges JSON von %s", peer)
                continue
            kind = data.get("type")
            if kind == "hello":
                if isinstance(data.get("device"), str) and data["device"]:
                    session.device = data["device"][:64]
                name = device_name(data.get("mac"))
                if name:
                    session.device = name
                log.info("Gerät meldet sich: %s (Kennung %s, Board %s, MAC %s)", session.device,
                         str(data.get("device"))[:64], data.get("board", "?"), str(data.get("mac", "?"))[:17])
                board = data.get("board", LEGACY_BOARD)
                image = FIRMWARE.get(board) if isinstance(board, str) else None
                fw, available = data.get("fw"), image.version() if image else None
                if isinstance(fw, str) and available and fw != available:
                    log.info("Gerät hat Firmware %s, biete %s an", fw[:40], available)
                    await send_json(ws, type="ota", version=available)
            elif kind == "ping":
                await send_json(ws, type="pong", t=data.get("t"))
            elif kind == "audio_start":
                session.cancel_reply()            # Unterbrechen: neue Frage beendet die alte Antwort
                session.audio.clear()
                session.source = "wake" if data.get("source") == "wake" else "button"
                session.duck()
            elif kind == "audio_cancel":
                session.audio.clear()             # zu kurz gedrückt, verwerfen
                session.schedule_unduck(0)
            elif kind == "audio_end":
                pcm = bytes(session.audio)
                session.audio.clear()
                session.cancel_reply()
                session.task = asyncio.create_task(session.respond(pcm))
            else:
                log.info("Unbekannter Nachrichtentyp: %s", kind)
    except ConnectionClosed:
        pass
    finally:
        session.cancel_reply()
        session.schedule_unduck(0)
        log.info("Gerät getrennt: %s", peer)


async def main() -> None:
    global ENGINES
    if not DEVICE_TOKEN:
        raise SystemExit("DEVICE_TOKEN ist nicht gesetzt")
    if not os.environ.get("ANTHROPIC_API_KEY"):
        raise SystemExit("ANTHROPIC_API_KEY ist nicht gesetzt")
    ENGINES = Engines()
    async with serve(
        handle, HOST, PORT,
        process_request=check_token,
        compression=None,         # PCM lässt sich kaum komprimieren, spart CPU
        max_size=64 * 1024,
        ping_interval=20,
        ping_timeout=20,
        close_timeout=120,        # nach dem Firmware-Image nicht nach 10 s hart trennen
        open_timeout=120,         # das Firmware-Image läuft über denselben Aufbau, das Gerät schreibt dabei in den Flash
    ) as server:
        log.info("Lausche auf %s:%d", HOST, PORT)
        await server.serve_forever()


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    for noisy in ("httpx", "httpx2", "huggingface_hub"):
        logging.getLogger(noisy).setLevel(logging.WARNING)
    asyncio.run(main())
