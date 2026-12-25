# Protokoll zwischen Gerät und Server

Eine WebSocket-Verbindung: `ws://<server>:8765/ws`, nur im LAN.

## Anmeldung
Das Gerät schickt beim Verbindungsaufbau den Header
`Authorization: Bearer <DEVICE_TOKEN>`. Ist das Token falsch, antwortet der Server mit HTTP 401 und baut keine WebSocket-Verbindung auf.

## Ton
Binäre Nachrichten: PCM, 16 Bit signed little-endian, mono, 16 kHz. In beide Richtungen typischerweise 640 Byte (20 ms) je Nachricht. Der Server rechnet andere Abtastraten selbst um, etwa die von Piper.

## Steuerung (JSON-Text)

| Richtung | Nachricht | Bedeutung |
|---|---|---|
| Server → Gerät | `{"type":"hello","server":"...","version":1}` | nach dem Verbindungsaufbau |
| Gerät → Server | `{"type":"hello","device":"...","audio":{"format":"pcm_s16le","rate":16000,"channels":1}}` | nach dem Verbindungsaufbau |
| Gerät → Server | `{"type":"ping","t":<ms>}` | Messung der Umlaufzeit |
| Server → Gerät | `{"type":"pong","t":<ms>}` | gleicher Wert `t` zurück |
| Gerät → Server | `{"type":"audio_start"}` | Beginn einer Aufnahme |
| Gerät → Server | `{"type":"audio_end"}` | Ende der Aufnahme, kommt nach dem letzten Tonblock |
| Server → Gerät | `{"type":"audio_end"}` | der Server hat seinen Ton vollständig gesendet |

Unbekannte Nachrichtentypen werden auf beiden Seiten ignoriert.

## Etappe 3
Der Server schickt den empfangenen Ton nach `audio_end` unverändert zurück (Echo). Ton wird nicht gespeichert.
