# Sprachassistent für das LAFVIN AI Chatbot Kit

Eigene Firmware und eigener Server für das LAFVIN AI Chatbot Kit (ESP32-S3 N16R8 mit
ES8311, ES7210 und ST7789-Display). Die Firmware läuft auch auf dem Waveshare
ESP32-S3-Touch-LCD-1.54, dort mit einem sprechenden Gesicht auf dem Display. Kein Hersteller-Clouddienst: Das Gerät spricht nur mit
einem Server im eigenen Netz. Der Assistent versteht und spricht Deutsch.

```
ESP32-S3  <-- WebSocket im LAN -->  Server  -->  Claude-API (Antworten, optional Websuche)
"Computer", Ton, Display            Parakeet (Spracherkennung, lokal)
                                    Gemini TTS (Sprachausgabe), Rückfall Piper lokal
                                    Home Assistant (Licht, Musik, Wetter), optional
```

## Was er kann

- Aktivierungswort „Computer“ (ESP-SR, läuft auf dem Gerät), alternativ Taste UP oder DOWN halten
- Unterbrechen mit „Computer“, während er spricht (Echounterdrückung mit Lautsprecher-Referenz)
- Antworten über Claude mit Gedächtnis (Notizen bleiben über Gespräche hinweg erhalten)
- Uhrzeit, Wetter und Websuche
- Licht und Musik über Home Assistant und Music Assistant, nur Geräte aus einer Erlaubnisliste
- Anzeige: Zustand, Frage und Antwort im Sprechtempo, WLAN, Server, Lautstärke
- Lautstärke per Tastendruck, wird gespeichert
- Einrichtung ohne Flashen über ein eigenes WLAN mit Webseite
- Updates über WLAN vom eigenen Server, mit Rückfall auf die alte Firmware

## Datenschutz

Tonaufnahmen verlassen das Heimnetz nicht: Die Spracherkennung läuft auf dem Server.
An Dienste außerhalb gehen:

- an Anthropic (Claude-API): der erkannte Text, der Gesprächsverlauf, die Notizen,
  Gerätenamen und Zustände aus Home Assistant und Suchanfragen
- an Google (Gemini TTS): der Antworttext zum Vorlesen

Ohne Gemini-Schlüssel liest Piper lokal vor. Die Websuche lässt sich mit `WEB_SEARCH=0` abschalten.

## Hardware

Zusammenbau und Verkabelung des Kits beschreibt die
[Doku von LAFVIN](https://lafvin-ai-chatbot.readthedocs.io/en/latest/Tutorial/0.quick_start.html).
Pinbelegung und Stolperfallen stehen in `firmware/main/board_lafvin.h` und `CLAUDE.md`.
Wichtig:

- zum Flashen den **UART-Port** (CP210x) nehmen, nicht den nativen USB-Port (dessen D+/D- sind die Tasten UP/DOWN)
- Stromversorgung mit mindestens 2 A, bei voller Lautstärke bricht sonst die Spannung ein

Zweites Board: [Waveshare ESP32-S3-Touch-LCD-1.54](https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.54)
(im Gehäuse, Pins in `firmware/main/board_waveshare_154.h`). Geflasht wird über den einen
USB-C-Port. Tasten: mittlere Taste halten = sprechen, Plus/Minus = Lautstärke, Plus und
Minus 3 s = Einrichtung. Touch, Lagesensor, SD-Karte und Akku nutzt die Firmware nicht.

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
wenn UP und DOWN 3 Sekunden zusammen gehalten werden.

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
