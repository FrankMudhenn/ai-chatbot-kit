# Sprachassistent auf dem LAFVIN AI Chatbot Kit (ESP32-S3)

## Ziel
Eigene Firmware und ein eigener Server im Heimnetz statt der mitgelieferten Software.

- Keine Xiaozhi-Firmware, kein xiaozhi.me und kein anderer Hersteller-Clouddienst.
- Tonaufnahmen verlassen das Heimnetz nicht.
- Der Assistent versteht und spricht Deutsch.
- Antworte dem Nutzer auf Deutsch.

## Status der Angaben
- **[Quelle]**: aus dem Projekt https://github.com/achir1015/esp32s3-lafvin-ai-chatbot, nicht von LAFVIN bestätigt. In Etappe 1 am Gerät prüfen.
- **[Vorschlag]**: noch nicht mit dem Nutzer entschieden. Vor dem Umsetzen kurz bestätigen lassen.

Das Quellprojekt hatte zuletzt keine erkennbare Lizenz. Nur zum Nachschlagen verwenden, keinen Code übernehmen.

Zweite Quelle: die Firmware von LAFVIN, ein angepasster Xiaozhi-Fork unter MIT-Lizenz, https://github.com/lafvintech/LAFVIN-AI-Chatbot (Branch `src`, Board `main/boards/lafvin-aichatbot/`). Sie bestätigt Pins, Display-Ausrichtung, ES7210 an 0x82 (8 Bit) und die LED an GPIO 48. Dort ist `AUDIO_INPUT_REFERENCE` gesetzt, der ES7210 nimmt also zusätzlich das Lautsprechersignal als Referenz für die Echounterdrückung auf. Wir schreiben trotzdem eigenen Code.

## Hardware
- ESP32-S3 N16R8: 16 MB Flash, 8 MB Octal-PSRAM
- LAFVIN AI Chatbot Shield
- Display: 2,0" ST7789, 320x240 [Quelle]
- Audio: ES8311 (Lautsprecher), ES7210 (Mikrofon), Verstärker [Quelle]
- WLAN: nur 2,4 GHz

### Pinbelegung [Quelle, LAFVIN-Doku]
Die Werte stimmen mit der Verkabelungstabelle der LAFVIN-Doku überein: https://lafvin-ai-chatbot.readthedocs.io/en/latest/Tutorial/2.hardware_connect.html. Diese Tabelle gilt für das Breadboard. Für die feste Steckverbindung auf dem Shield zeigt die Doku nur ein Bild. Wir nutzen die feste Steckverbindung, deshalb in Etappe 1 bestätigen. Chips, I2C-Adressen und Display-Auflösung nennt die Doku nicht, die bleiben [Quelle]. Die Doku spricht von 4 Tasten, ordnet aber nur UP und DOWN einen GPIO zu.

| Funktion | GPIO |
|---|---|
| Display SCK | 41 |
| Display MOSI | 40 |
| Display CS | 47 |
| Display DC | 39 |
| Display Hintergrundlicht | 42 |
| Display Reset | hängt am RST des Boards, kein eigener GPIO |
| I2C SDA / SCL | 1 / 2 |
| I2S MCLK | 38 |
| I2S BCLK | 14 |
| I2S WS | 13 |
| I2S Daten zum Lautsprecher (ESP-Ausgang) | 45 |
| I2S Daten vom Mikrofon (ESP-Eingang) | 12 |
| Verstärker ein (PA_EN) | 48 |
| Taste BOOT | 0 |
| Taste UP | 20 |
| Taste DOWN | 19 |

I2C-Adressen (7 Bit): ES8311 = 0x18, ES7210 = 0x41

### Stolperfallen
- UP und DOWN (GPIO 20/19) sind zugleich D+/D- des nativen USB-Ports. Zum Flashen und für den Monitor den **UART-Port (CP210x)** verwenden.
- `DOUT-45` und `DIN-12` auf dem Shield sind aus Sicht des ESP32 beschriftet. Nicht vertauschen.
- GPIO 35 bis 37 gehören beim N16R8 zum Octal-PSRAM. Nicht verwenden.
- GPIO 0 und 45 sind Strapping-Pins. Ihr Pegel beim Start beeinflusst das Booten.
- Manche Codec-Treiber erwarten 8-Bit-I2C-Adressen (0x18 wird 0x30, 0x41 wird 0x82). Vorher in der Treiberdoku prüfen.
- Lautstärke beim ersten Test niedrig einstellen.
- Stromversorgung: Bei Lautstärke 100 flimmert am USB-Port des PCs das Display, weil die Spannung einbricht. Deshalb über ein Netzteil mit mindestens 2 A oder einen aktiven Hub am UART-Port versorgen. Kein Netzteil an den nativen USB-Port: D+/D- sind die Tasten UP/DOWN, und ob die beiden Buchsen über Dioden getrennt sind, ist ungeprüft. In Etappe 6 die Spitzen per Software begrenzen.
- Messwerte aus Etappe 3: Ping über WLAN 50 bis 70 ms, 3 s Ton (96000 Byte) hin und zurück ohne Verluste. Der Router bietet FT (802.11r) an, die ersten Verbindungsversuche scheitern, nach etwa 10 s steht die Verbindung.
- Der WLAN-Treiber von Espressif schreibt auf INFO den Netzwerknamen ins Log, deshalb steht er auf WARN.
- Messwerte aus Etappe 2: Sprache aus etwa 30 cm Abstand ergibt bei 30 dB Mikrofonverstärkung rund -31 dBFS RMS, Spitzen um 20 %. Mikrofon L und R liefern praktisch dasselbe Signal, ein Kanal genügt. Der Testton mit 25 % Aussteuerung ist bei Lautstärke 100 nur mäßig laut. Die Standardkurve von esp_codec_dev (1..100 entspricht -49,5..0 dB) lässt die untere Hälfte fast unhörbar, die Kurve in Etappe 6 anpassen.
- An GPIO 48 hängt neben PA_EN auch die WS2812-RGB-LED der Hauptplatine (am Gerät geprüft). Jeder Pegelwechsel an PA_EN ist für die LED ein Datenbit, und Daten an die LED schalten den Verstärker kurz. Deshalb die LED beim Start einmal ausschalten, PA_EN danach möglichst eingeschaltet lassen und über den ES8311 stumm schalten.

## Zweites Board: Waveshare ESP32-S3-Touch-LCD-1.54 (seit 2026-12-30)
Im Gehäuse, nur ein USB-C-Port, darüber Flashen und Log (USB-Serial/JTAG). Werks-Firmware
(Testprogramm von Waveshare und Xiaozhi 2.0.5) vor dem ersten Flashen vollständig gesichert,
liegt lokal beim Nutzer (nicht im Repo). Pins in `firmware/main/board_waveshare_154.h`, aus
Waveshare-Doku und Schaltplan, abgeglichen mit der Xiaozhi-Board-Konfiguration (MIT, nur Fakten).
- ES8311 0x18, ES7210 0x40. Mikrofone an MIC1/MIC2, Lautsprecher über Teiler an MIC3.
  TDM-Reihenfolge MIC1, MIC3, MIC2, MIC4 (am Gerät gemessen): Mikrofon Kanal 0, Referenz Kanal 1.
  Referenz bei Ton -54 dBFS (LAFVIN -22), Wirkung auf die Echounterdrückung noch ungeprüft.
- Tasten aktiv low: Mitte GPIO 5 (halten = sprechen), Plus GPIO 4, Minus GPIO 0 (BOOT).
- Kein Akku (vom Nutzer entschieden): BAT_EN (GPIO 2) bleibt unberührt.
- Anzeige: sprechendes Gesicht „Digitalmoderator“ (ui_face.c, Grafiken in firmware/assets/face,
  OpenAI-generiert, vom Nutzer zur Veröffentlichung freigegeben, Herkunft in README genannt).
  Mund folgt dem Pegel der Antwort, Zustände als farbiger Rahmen, kein Gesprächstext.
  Ruhezustand (vom Nutzer gewählt am 2026-12-30): blinzeln und „hm“, nach 20 s ohne Gespräch
  Einschlafen (Atmen, „Z“, Hintergrundlicht 15 %, quadratisch also etwa 2 % Tastgrad; 60 % und
  damit 36 % Tastgrad sahen am Gerät nicht dunkler aus, 15 % vom Nutzer bestätigt).
  Verworfen: Bildstörungen (sahen nach echtem Fehler aus) und Kopfdrehen.
  Der ES7210 antwortet nach einem Neustart ohne Stromunterbrechung manchmal nicht (3 von etwa
  6 Starts am 2026-12-30). Die Firmware versucht es deshalb bis zu fünfmal und startet sonst neu.
- Touch CST816D (Chip-ID 0xB6) an I2C 0x15, INT GPIO 48, RST GPIO 47. Zweimal Tippen wirkt wie
  das Aktivierungswort (vom Nutzer gewünscht am 2026-12-30), Erkennung per Software.
- Firmware-Image auf dem Server firmware/ws154.bin. Gerätenamen (seit 2026-12-30): Das Gerät meldet
  Kennung `<board>-<mac4>` und MAC, der Server vergibt Namen aus `server/devices.json` (nicht im Repo).
  Das erste Waveshare heißt „Bad“ (soll ins Badezimmer, dort kommt ein Louder-ESP32 an den Lautsprecher).
  Standard-Player je Gerät (vom Nutzer gewünscht am 2026-12-30): der Player gleichen Namens aus
  ha_allow.json, sonst standard_player.
- Aktivierungswort „Hey Buddy“ (wn10_en_heybuddy, Schwelle des Modells), vom Nutzer am 2026-12-30
  zum Ausprobieren gewählt, weil „Computer“ hier schlecht reagierte. Das LAFVIN-Kit behält
  „Computer“ (Wunsch des Nutzers). Einstellbar je Board: CONFIG_WAKE_WORD_MODEL/_TEXT/_THRESHOLD_PCT.
  Das Modell liegt in der Partition „model“, die das Update über WLAN nicht erneuert: Wortwechsel nur per USB.

## Architektur [Vorschlag]
```
ESP32-S3  <-- WebSocket im LAN -->  Server  -->  Sprachmodell
Ton, Display, Tasten                Parakeet, Ablauf, Gemini-TTS
```

**Firmware:** ESP-IDF mit `esp_codec_dev` für beide Audio-Chips. Der ESP32 nimmt auf, spielt ab und zeigt den Zustand an, mehr nicht.

**Server (Python):**
1. Spracherkennung lokal mit NVIDIA Parakeet TDT 0.6B v3 (int8, ONNX-Export von istupakov, Lizenz CC-BY-4.0) über `onnx-asr` 0.13.0 (MIT), vom Nutzer entschieden am 2026-12-25. Auf der Container-CPU 0,3 bis 0,8 s je Frage, englische Titel werden gut erkannt. Alternative mit `STT_ENGINE=whisper`: `faster-whisper` 1.2.1 mit Modell small, etwa 1,7 s je Frage.
2. Antwort über die Claude-API oder ein lokales Modell, hinter einer austauschbaren Schnittstelle
3. Sprachausgabe über Google Gemini TTS (vom Nutzer entschieden am 2026-12-25): Modell `gemini-3.8-flash-lite-tts`, Stimme Charon, gestreamt über die Interactions-API (`/v1beta/interactions`), Ausgabe 24 kHz, auf dem Server auf 16 kHz umgerechnet (16 kHz lehnt die API ab). Schlüssel als `GEMINI_API_KEY` auf dem Server. Kette: Lite, dann `gemini-3.8-flash-tts`. `gemini-2.5-flash-preview-tts` wurde am 2026-12-25 wieder entfernt, weil Google es in Kürze abschaltet (Angabe des Nutzers). Google begrenzt in Tier 1 die Anfragen pro Tag und Modell unabhängig vom Guthaben, Rücksetzung um Mitternacht Pacific-Zeit; ein Modell mit HTTP 429 wird höchstens 30 min übersprungen. Tagesbudget für Gemini TTS: 1 USD (vom Nutzer festgelegt am 2026-12-25, `TTS_DAILY_LIMIT_USD`), danach spricht Piper bis Mitternacht Ortszeit. Rückfall bei Fehlern: Piper lokal (`piper-tts` 1.9.2, GPL-3.0, nur als Abhängigkeit), Stimme `de_DE-thorsten-low`. Lokal getestet und verworfen, weil am Gerät kaum verständlich und ohne englische Aussprache: alle deutschen Piper-Stimmen einschließlich Ramona und Kyutai Pocket TTS. Die Sprachausgabe bleibt austauschbar.

**Protokoll:** Ton binär als PCM, 16 Bit, mono, 16 kHz. Steuerung und Zustände als JSON. Andere Abtastraten der Sprachausgabe rechnet der Server um.

**Datenschutz:** Mit der Claude-API verlässt der erkannte Text samt Gesprächsverlauf das Heimnetz, mit einem lokalen Modell nichts. Mit Gemini TTS geht zusätzlich der Antworttext an Google (Paid Tier). Mit der Websuche (Server-Werkzeug der Claude-API, abschaltbar mit WEB_SEARCH=0) gehen Suchanfragen über Anthropic an einen Suchdienst. Schutz gegen eingeschleuste Anweisungen: Nach einer Suche führt der Server im selben Wortwechsel keine eigenen Werkzeuge aus (kein Schalten, keine Musik, keine Notizen), die Persona behandelt Suchergebnisse als Daten. Tonaufnahmen bleiben im Heimnetz. Gedächtnis (vom Nutzer gewünscht am 2026-12-25): Der Verlauf bleibt je Gerät bis zu 6 Stunden im Arbeitsspeicher. Notizen, die Claude mit den Werkzeugen merken/vergessen anlegt, liegen dauerhaft in `server/memory.json` (nicht im Repo) und gehen zu Beginn jedes Gesprächs an Claude. Den Verlauf auf der Platte zu speichern hat der Nutzer am 2026-12-25 vorerst abgelehnt.

## Verzeichnisse [Vorschlag]
```
firmware/   ESP-IDF-Projekt, alle Pins in einer Datei board.h
server/     Python-Server
docs/       Protokoll und Messergebnisse
```

## Etappen
Eine Etappe nach der anderen. Erst weitergehen, wenn der Nutzer den Test am Gerät bestätigt hat.

1. ✅ **Hardware prüfen** (am Gerät bestätigt am 2026-12-25): I2C-Scan findet 0x18 und 0x41, das Display zeigt Text mit richtigen Farben und richtiger Ausrichtung, alle Tasten reagieren.
2. ✅ **Ton** (am Gerät bestätigt am 2026-12-25): Testton abspielen, danach 3 Sekunden aufnehmen und wiedergeben.
3. ✅ **Netz** (am Gerät bestätigt am 2026-12-25): WLAN mit automatischem Wiederverbinden, WebSocket zum Server, Ton hin und zurück.
4. ✅ **Gespräch** (am Gerät bestätigt am 2026-12-25): Taste halten, sprechen, loslassen, Antwort hören. Noch kein Aktivierungswort.
5. ✅ **Anzeige** (am Gerät bestätigt am 2026-12-25): Zustände bereit, hört zu, denkt, spricht und Fehler.
6. ✅ **Alltag** (am Gerät bestätigt am 2026-12-25): Einrichtung ohne neues Flashen, Lautstärke über UP/DOWN, Server startet automatisch. Vorgezogen aus Etappe 8: Aktivierungswort „Computer“ mit ESP-SR (vom Nutzer gewünscht am 2026-12-25, Lizenz akzeptiert, siehe docs/abhaengigkeiten.md). Am Gerät: Lautstärke 70 ohne Flimmern, „Computer“ wird mit einem Mikrofon und Schwelle 0,55 zuverlässig erkannt, Frage endet nach 0,5 s Stille. Einrichtung ohne Flashen über eigenes WLAN und Webseite (UP+DOWN 3 s), am Gerät bestätigt. Echounterdrückung mit der Referenz am ES7210 (TDM, Kanal 0 Mikrofon, Kanal 1 Lautsprecher): „Computer“ unterbricht die Antwort, am Gerät bestätigt, Ton bleibt unverändert.
7. ✅ **Hausautomation** (am Gerät bestätigt am 2026-12-25: Licht, Musik, Warteschlange, Playlists über eine Erlaubnisliste in server/ha_allow.json, Vorlage ha_allow.example.json): Der Assistent steuert Home Assistant, auch Musik über Music Assistant (vom Nutzer ausdrücklich gewünscht, entschieden am 2026-12-25). Details siehe Abschnitt „Home Assistant“. Musik absenken (am Gerät bestätigt am 2026-12-25, seit 2026-12-30 auf Wunsch des Nutzers standardmäßig aus, einschalten mit DUCK_FACTOR=0.2): Bei audio_start senkt der Server laufende Player auf DUCK_FACTOR (0,2) und stellt sie nach der Antwort zurück. Ein Lautstärkebefehl während der Absenkung wird erst danach wirksam, Status und relative Änderungen gehen vom Wert vor dem Absenken aus. Nach dem Aktivierungswort nimmt das Gerät höchstens 12 s auf, eine Pause zählt erst nach 0,4 s Sprache.
8. ✅ **Optional:** Updates über WLAN (am Gerät bestätigt am 2026-12-25, mehrfach am Netzteil: Download, Neustart in die andere Partition, Bestätigung). Ablauf: `idf.py build`, dann `firmware/deploy_ota.sh <ssh-ziel>`; Geräte holen die neue Version beim nächsten Verbinden im Ruhezustand. Erreicht eine neue Firmware den Server nicht, startet nach dem nächsten Neustart die alte. Die Partitionstabelle (ota_0, ota_1, model) lässt sich nur über USB ändern. (Aktivierungswort und Unterbrechen sind in Etappe 6 vorgezogen.)

## Home Assistant
- Zugang über die REST- oder WebSocket-API von Home Assistant mit einem langlebigen Token. Der Nutzer legt den Token selbst an und gibt ihn über Komla als `HA_TOKEN` auf den Server, Adresse als `HA_URL`. Nie im Chat, im Log oder in Git.
- Claude bekommt Werkzeuge (tool use) mit einer **Erlaubnisliste**, welche Aktionen auf welchen Geräten erlaubt sind, etwa Licht, Heizung oder Mediaplayer. Keine beliebigen Aktionsaufrufe.
- Musik: Music Assistant ist als Integration in Home Assistant eingebunden. Abgespielt wird über die Aktion `play_media` der Domain `music_assistant` mit einem Player von Music Assistant als Ziel.
- Die entity_ids der Geräte aus Home Assistant abfragen, nicht raten. Aktionsnamen und Parameter in der aktuellen Doku von Home Assistant und Music Assistant nachlesen, nicht aus dem Gedächtnis.
- Die Conversation-API von Home Assistant (`/api/conversation/process`) wäre eine Alternative. Direkte Aktionen sind aber berechenbarer und deshalb der Standard.
- Datenschutz: Gerätenamen und Zustände gehen als Teil des Gesprächs an die Claude-API.

## Öffentliches Repo
Das Repo soll öffentlich werden. Deshalb gilt von Anfang an:
- Alles, was eingecheckt wird, gilt als veröffentlicht, auch in der Git-Historie. Ein versehentlich eingecheckter Wert muss als kompromittiert gelten und wird ausgetauscht, nicht nur gelöscht.
- Keine echten IPs, Hostnamen, Tokens, WLAN-Daten oder Namen aus dem Heimnetz in Code, Doku, Logs oder Commit-Nachrichten. Platzhalter wie `192.168.x.y` oder `assistent.local` verwenden.
- Konfiguration über Beispieldateien: `server/.env.example`, `firmware/sdkconfig.defaults` ohne Geheimnisse. `sdkconfig` und `.env` stehen in `.gitignore`.
- Keine Modelldateien (Whisper, Piper) einchecken. Sie werden per Skript geladen. Piper-Stimmen haben eigene Lizenzen, die in der Doku nennen.
- Keine Tonaufnahmen und keine Mitschnitte von Gesprächen in `docs/`.
- Code aus dem Quellprojekt nicht übernehmen (keine Lizenz, siehe oben). Eigene Lösungen schreiben, nur Fakten wie Pinbelegungen nachschlagen.
- Lizenz: MIT (siehe LICENSE). Neue Abhängigkeiten müssen damit vereinbar sein, ihre Lizenzen in der Doku nennen.
- Commits mit der noreply-Adresse von GitHub, nicht mit der privaten Adresse.

## Regeln
- API-Keys nur auf dem Server, als Umgebungsvariable. Nie in Firmware, Log oder Git.
- WLAN-Zugangsdaten nicht einchecken. Nur eine Beispieldatei ohne echte Werte ablegen.
- Den Server nur im LAN erreichbar machen und das Gerät per Token anmelden.
- Audioaufnahmen nicht dauerhaft speichern, außer der Nutzer schaltet es zum Debuggen ein.
- Vor `erase-flash` nachfragen.
- Netzwerk- und Audioaufgaben dürfen sich nicht gegenseitig blockieren.
- Bibliotheksversionen festschreiben und APIs in der aktuellen Doku prüfen, nicht raten.
- Kompilieren ist kein Funktionstest. Klar sagen, was am Gerät noch ungeprüft ist.

## Entwicklungsrechner: Fedora
Der Port ist meist `/dev/ttyUSB0`. Fehlt der Zugriff:
```bash
sudo usermod -aG dialout $USER   # danach neu anmelden
```

Festgeschriebene Versionen:
- ESP-IDF **v5.5.7**, in `~/esp/esp-idf`. Die Umgebung pro Terminal aktivieren mit `. ~/esp/esp-idf/export.sh`.
- `espressif/esp_codec_dev` **1.6.2**. Auf ESP-IDF 6 erst wechseln, wenn `esp_codec_dev` 2.0 stabil ist.

Firmware bauen und flashen, mit aktivierter ESP-IDF-Umgebung:
```bash
cd firmware
idf.py set-target esp32s3        # nur beim ersten Mal
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

## Entscheidungen (2026-12-25)
1. Firmware mit **ESP-IDF**, nicht Arduino.
2. Der Server läuft in einem Container auf dem lokalen Proxmox-Server. Die Einrichtung ist angefragt. Details der Infrastruktur (IPs, Hostnamen, Zugänge) kommen nicht ins Repo.
3. Antworten über die **Claude-API**. Die Schnittstelle bleibt trotzdem austauschbar.
