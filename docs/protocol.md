# Protokoll zwischen Gerät und Server

Eine WebSocket-Verbindung: `ws://<server>:8765/ws`, nur im LAN.

## Anmeldung
Das Gerät schickt beim Verbindungsaufbau den Header
`Authorization: Bearer <DEVICE_TOKEN>`. Ist das Token falsch, antwortet der Server mit HTTP 401 und baut keine WebSocket-Verbindung auf.

## Ton
Binäre Nachrichten: PCM, 16 Bit signed little-endian, mono, 16 kHz. In beide Richtungen typischerweise 640 Byte (20 ms) je Nachricht. Der Server rechnet andere Abtastraten der Sprachausgabe selbst um.

## Steuerung (JSON-Text)

| Richtung | Nachricht | Bedeutung |
|---|---|---|
| Server → Gerät | `{"type":"hello","server":"...","version":2}` | nach dem Verbindungsaufbau |
| Gerät → Server | `{"type":"hello","device":"<board>-<mac4>","board":"<board>","mac":"aa:bb:cc:dd:ee:ff","fw":"<version>","audio":{"format":"pcm_s16le","rate":16000,"channels":1}}` | nach dem Verbindungsaufbau, `fw` ist die Firmware-Version. Den Namen des Geräts (Gesprächsverlauf, Log) nimmt der Server aus `server/devices.json` nach `mac`, sonst gilt `device` |
| Server → Gerät | `{"type":"ota","version":"..."}` | der Server hat eine andere Firmware; das Gerät lädt sie im Ruhezustand über `GET /firmware.bin` (gleicher Host und Port, gleiches Bearer-Token) und startet neu |
| Gerät → Server | `{"type":"ping","t":<ms>}` | Messung der Umlaufzeit |
| Server → Gerät | `{"type":"pong","t":<ms>}` | gleicher Wert `t` zurück |
| Gerät → Server | `{"type":"audio_start","source":"wake"}` | Beginn einer Aufnahme; `source` ist `wake` (Aktivierungswort) oder `button` (Taste). Erkennt der Server bei `wake` keinen Text, antwortet er nicht. |
| Gerät → Server | `{"type":"audio_end"}` | Ende der Aufnahme, kommt nach dem letzten Tonblock |
| Gerät → Server | `{"type":"audio_cancel"}` | Aufnahme verwerfen (Taste kürzer als 0,3 s gedrückt) |
| Server → Gerät | `{"type":"state","state":"thinking"}` | Server erkennt und überlegt |
| Server → Gerät | `{"type":"transcript","text":"..."}` | erkannte Frage, für die Anzeige |
| Server → Gerät | `{"type":"state","state":"speaking"}` | der erste Ton der Antwort folgt |
| Server → Gerät | `{"type":"reply","text":"..."}` | nächster Satz der Antwort, für die Anzeige (kommt vor dem Ton, das Gerät zeigt ihn im Sprechtempo) |
| Server → Gerät | `{"type":"error","message":"..."}` | Fehler auf dem Server, kurz für die Anzeige |
| Server → Gerät | `{"type":"audio_end"}` | der Server hat seinen Ton vollständig gesendet |

Unbekannte Nachrichtentypen werden auf beiden Seiten ignoriert.

## Ablauf eines Wortwechsels (ab Etappe 4)
1. BOOT gedrückt: Das Gerät schickt `audio_start` und streamt den Ton.
2. BOOT losgelassen: `audio_end`. Der Server erkennt den Text (Parakeet, wahlweise faster-whisper), fragt Claude (gestreamt) und lässt die Antwort Satz für Satz sprechen (Gemini TTS, Rückfall Piper).
3. Der Server schickt den Ton höchstens 2 s vor der Echtzeit, damit der Puffer im Gerät (8 s) nicht überläuft, und zum Schluss `audio_end`.
4. Ein neues `audio_start` während einer Antwort bricht sie ab.

Ton wird nur im Arbeitsspeicher gehalten und nicht gespeichert. Erkannte Fragen stehen nur mit `LOG_TRANSCRIPTS=1` im Log.
