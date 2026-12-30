# Sprachassistent für ESP32-S3 (LAFVIN AI Chatbot Kit und Waveshare 1.54)

Eigene Firmware und eigener Server für zwei ESP32-S3-Geräte mit ES8311, ES7210 und
ST7789-Display:

- **LAFVIN AI Chatbot Kit** (ESP32-S3 N16R8, Display 320x240): zeigt Zustand, Frage und Antwort als Text
- **Waveshare ESP32-S3-Touch-LCD-1.54** (Display 240x240, im Gehäuse): zeigt ein sprechendes Gesicht

Kein Hersteller-Clouddienst: Die Geräte sprechen nur mit einem Server im eigenen Netz.
Der Assistent versteht und spricht Deutsch.

```
ESP32-S3  <-- WebSocket im LAN -->  Server  -->  Claude-API (Antworten, optional Websuche)
Wort, Ton, Display                  Parakeet (Spracherkennung, lokal)
                                    Gemini TTS (Sprachausgabe), Rückfall Piper lokal
                                    Home Assistant (Licht, Musik, Wetter), optional
```

## Was er kann

- Aktivierungswort (ESP-SR, läuft auf dem Gerät), alternativ eine Taste halten
- Unterbrechen mit dem Aktivierungswort, während er spricht (Echounterdrückung mit Lautsprecher-Referenz)
- Antworten über Claude mit Gedächtnis (Notizen bleiben über Gespräche hinweg erhalten)
- Uhrzeit, Wetter und Websuche
- Licht und Musik über Home Assistant und Music Assistant, nur Geräte aus einer Erlaubnisliste
- Anzeige je nach Gerät: Text oder sprechendes Gesicht (siehe unten)
- Lautstärke per Tastendruck, wird gespeichert
- Einrichtung ohne Flashen über ein eigenes WLAN mit Webseite
- Updates über WLAN vom eigenen Server, mit Rückfall auf die alte Firmware

## Die beiden Geräte

| | LAFVIN AI Chatbot Kit | Waveshare ESP32-S3-Touch-LCD-1.54 |
|---|---|---|
| Display | 2,0" 320x240 | 1,54" 240x240 |
| Anzeige | Zustand, Frage und Antwort im Sprechtempo, WLAN, Server, Lautstärke | Gesicht „Digitalmoderator“: Mund folgt der Antwort, Zustand als farbiger Rahmen, Statusleiste nur kurz nach Änderungen |
| Aktivierungswort | „Computer“ | „Hey Buddy“ |
| Sprechen per Taste | UP oder DOWN halten | mittlere Taste halten |
| Lautstärke | UP / DOWN | Plus / Minus |
| Einrichtung | UP und DOWN 3 s halten | Plus und Minus 3 s halten |
| Ruhezustand | Anzeige „bereit“ | blinzelt, nach 20 s schläft er ein (Atmen, „Z“, Display gedimmt) |
| Flashen und Log | UART-Port (CP210x), `/dev/ttyUSB0` | einziger USB-C-Port, `/dev/ttyACM0` |
| Firmware-Image | `lafvin.bin` | `ws154.bin` |

Das Aktivierungswort ist je Board einstellbar (`CONFIG_WAKE_WORD_MODEL`, `_TEXT`,
`_THRESHOLD_PCT`). Das Modell liegt in einer eigenen Partition, die das Update über WLAN
nicht erneuert: Ein anderes Wort braucht einmal Flashen über USB.

## Datenschutz

Tonaufnahmen verlassen das Heimnetz nicht: Die Spracherkennung läuft auf dem Server.
An Dienste außerhalb gehen:

- an Anthropic (Claude-API): der erkannte Text, der Gesprächsverlauf, die Notizen,
  Gerätenamen und Zustände aus Home Assistant und Suchanfragen
- an Google (Gemini TTS): der Antworttext zum Vorlesen

Ohne Gemini-Schlüssel liest Piper lokal vor. Die Websuche lässt sich mit `WEB_SEARCH=0` abschalten.

## Hardware

### LAFVIN AI Chatbot Kit

Zusammenbau und Verkabelung des Kits beschreibt die
[Doku von LAFVIN](https://lafvin-ai-chatbot.readthedocs.io/en/latest/Tutorial/0.quick_start.html).
Pinbelegung und Stolperfallen stehen in `firmware/main/board_lafvin.h` und `CLAUDE.md`.
Wichtig:

- zum Flashen den **UART-Port** (CP210x) nehmen, nicht den nativen USB-Port (dessen D+/D- sind die Tasten UP/DOWN)
- Stromversorgung mit mindestens 2 A, bei voller Lautstärke bricht sonst die Spannung ein

### Waveshare ESP32-S3-Touch-LCD-1.54

[Doku von Waveshare](https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.54). Pins und Messwerte
stehen in `firmware/main/board_waveshare_154.h`. Das Board sitzt im Gehäuse und hat außen
nur einen USB-C-Port; darüber laufen Flashen, Log und Strom.

- Mikrofone an MIC1/MIC2 des ES7210, die Lautsprecher-Referenz für die Echounterdrückung an MIC3
- Touch, Lagesensor, SD-Karte und Akku nutzt die Firmware nicht
- Vor dem ersten Flashen die Werks-Firmware sichern, sie lässt sich sonst nicht wiederherstellen:
  `esptool.py -p /dev/ttyACM0 read_flash 0 0x1000000 werk.bin`

## Server einrichten

Python 3.13, getestet auf Debian in einem LXC-Container (4 Kerne, 5 GB RAM, ohne GPU).

```bash
cd server
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
./download_models.sh            # Parakeet (etwa 630 MB) und eine Piper-Stimme
cp .env.example .env            # DEVICE_TOKEN, ANTHROPIC_API_KEY, GEMINI_API_KEY eintragen
.venv/bin/python app.py
```

Als Dienst: `sprachassistent.service` (eigener Benutzer, Neustart nach Absturz).
Home Assistant: `HA_URL` und `HA_TOKEN` in `.env`, erlaubte Geräte in `ha_allow.json`
(Vorlage `ha_allow.example.json`, entity_ids aus Home Assistant abfragen).
Namen für die Geräte (etwa den Raum) in `devices.json` nach MAC-Adresse (Vorlage
`devices.example.json`); ohne Eintrag heißt ein Gerät `<board>-<letzte 4 Stellen der MAC>`.
Gibt es in `ha_allow.json` einen Player mit dem Namen des Geräts, spielt die Musik ohne
Raumangabe dort, sonst auf `standard_player`.
Den Server nur im LAN erreichbar machen.

## Firmware bauen

ESP-IDF v5.5.7.

```bash
. ~/esp/esp-idf/export.sh
cd firmware
./build_board.sh lafvin                               # LAFVIN-Kit, Ordner build/
./build_board.sh lafvin -p /dev/ttyUSB0 flash         # das erste Mal über USB (Partitionstabelle, Modell)
./build_board.sh ws154                                # Waveshare 1.54, Ordner build-ws154/
./build_board.sh ws154 -p /dev/ttyACM0 flash
```

Das Board steht in der Einstellung `Sprachassistent -> Board` (menuconfig);
`build_board.sh` setzt sie über `sdkconfig.defaults.ws154`.

`firmware/secrets.env` (Vorlage `secrets.env.example`) ist optional. Ohne sie startet das
Gerät in der Einrichtung: Es öffnet das WLAN `ASSISTENT-XXXX`, das Passwort steht auf dem
Display, die Einstellungsseite ist `http://192.168.4.1`. Später startet die Einrichtung,
wenn beide Lautstärketasten 3 Sekunden zusammen gehalten werden.

Updates danach über WLAN: `./build_board.sh <board>`, dann `./deploy_ota.sh <ssh-ziel> <board>`.
Der Server hält je Board ein Image (`server/firmware/<board>.bin`); jedes Gerät holt beim
nächsten Verbinden die Version für sein Board.

## Doku

- `docs/protocol.md`: Protokoll zwischen Gerät und Server
- `docs/abhaengigkeiten.md`: Abhängigkeiten und ihre Lizenzen, auch die Einschränkung von ESP-SR
- `CLAUDE.md`: Entscheidungen, Messwerte und Arbeitsweise
- [Doku von LAFVIN](https://lafvin-ai-chatbot.readthedocs.io/en/latest/Tutorial/0.quick_start.html): Hardware, Zusammenbau, Verkabelung

## Grafiken

Das sprechende Gesicht auf dem Waveshare-Board („Digitalmoderator“, `firmware/assets/face`):
The graphical assets were created using OpenAI's image generation tools and are inspired
by 1980s low-poly CGI aesthetics.

## Lizenz

MIT, siehe `LICENSE`. ESP-SR (Aktivierungswort) hat eine eigene Lizenz, die nur die Nutzung
auf Chips von Espressif erlaubt, siehe `docs/abhaengigkeiten.md`.
