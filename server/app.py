"""Server des Sprachassistenten, Etappe 3: Echo.

Nimmt Ton vom Gerät entgegen und schickt ihn nach `audio_end` unverändert
zurück. Protokoll: docs/protocol.md

Konfiguration über Umgebungsvariablen (siehe .env.example):
  DEVICE_TOKEN  Pflicht, gleicher Wert wie in der Firmware
  HOST, PORT    Standard 0.0.0.0:8765. Nur im LAN erreichbar machen.
"""

import asyncio
import hmac
import json
import logging
import os
import time
from http import HTTPStatus

from websockets.asyncio.server import ServerConnection, serve
from websockets.exceptions import ConnectionClosed
from websockets.http11 import Request, Response

log = logging.getLogger("sprachassistent")

DEVICE_TOKEN = os.environ.get("DEVICE_TOKEN", "")
HOST = os.environ.get("HOST", "0.0.0.0")
PORT = int(os.environ.get("PORT", "8765"))

SAMPLE_RATE = 16000
BYTES_PER_SECOND = SAMPLE_RATE * 2
MAX_UTTERANCE_SECONDS = 30            # Schutz gegen endlose Aufnahmen
CHUNK_BYTES = 640                     # 20 ms je Nachricht zurück


def check_token(connection: ServerConnection, request: Request) -> Response | None:
    """Prüft das Bearer-Token schon beim Verbindungsaufbau."""
    if request.path != "/ws":
        return connection.respond(HTTPStatus.NOT_FOUND, "Not found\n")
    auth = request.headers.get("Authorization", "")
    token = auth.removeprefix("Bearer ").strip() if auth.startswith("Bearer ") else ""
    if not DEVICE_TOKEN or not hmac.compare_digest(token.encode(), DEVICE_TOKEN.encode()):
        log.warning("Verbindung von %s abgelehnt: falsches Token", connection.remote_address[0])
        return connection.respond(HTTPStatus.UNAUTHORIZED, "Unauthorized\n")
    return None


async def send_json(ws: ServerConnection, **msg) -> None:
    await ws.send(json.dumps(msg))


async def handle(ws: ServerConnection) -> None:
    peer = ws.remote_address[0]
    log.info("Gerät verbunden: %s", peer)
    await send_json(ws, type="hello", server="echo", version=1)

    # Ton nur im Arbeitsspeicher, wird nach dem Zurückschicken verworfen
    audio = bytearray()
    started = 0.0
    try:
        async for msg in ws:
            if isinstance(msg, bytes):
                if len(audio) + len(msg) <= MAX_UTTERANCE_SECONDS * BYTES_PER_SECOND:
                    audio.extend(msg)
                continue

            try:
                data = json.loads(msg)
            except json.JSONDecodeError:
                log.warning("Ungültiges JSON von %s", peer)
                continue
            kind = data.get("type")

            if kind == "hello":
                log.info("Gerät meldet sich: %s, Audio %s", data.get("device"), data.get("audio"))
            elif kind == "ping":
                await send_json(ws, type="pong", t=data.get("t"))
            elif kind == "audio_start":
                audio.clear()
                started = time.monotonic()
            elif kind == "audio_end":
                seconds = len(audio) / BYTES_PER_SECOND
                took = time.monotonic() - started if started else 0.0
                log.info("Ton empfangen: %.2f s in %.2f s, schicke ihn zurück", seconds, took)
                for i in range(0, len(audio), CHUNK_BYTES):
                    await ws.send(bytes(audio[i : i + CHUNK_BYTES]))
                await send_json(ws, type="audio_end")
                audio.clear()
            else:
                log.info("Unbekannter Nachrichtentyp: %s", kind)
    except ConnectionClosed:
        pass
    finally:
        log.info("Gerät getrennt: %s", peer)


async def main() -> None:
    if not DEVICE_TOKEN:
        raise SystemExit("DEVICE_TOKEN ist nicht gesetzt")
    async with serve(
        handle,
        HOST,
        PORT,
        process_request=check_token,
        compression=None,         # PCM lässt sich kaum komprimieren, spart CPU
        max_size=64 * 1024,
        ping_interval=20,
        ping_timeout=20,
    ) as server:
        log.info("Lausche auf %s:%d", HOST, PORT)
        await server.serve_forever()


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    asyncio.run(main())
