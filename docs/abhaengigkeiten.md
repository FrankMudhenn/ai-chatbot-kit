# Abhängigkeiten und Lizenzen

Der eigene Code steht unter MIT (siehe LICENSE). Die Abhängigkeiten bringen ihre eigenen Lizenzen mit.

## Firmware
| Komponente | Version | Lizenz |
|---|---|---|
| ESP-IDF | v5.5.7 | Apache-2.0 |
| espressif/esp_codec_dev | 1.6.2 | Apache-2.0 |
| espressif/led_strip | 3.1.1 | Apache-2.0 |
| espressif/esp_websocket_client | 1.9.0 | Apache-2.0 |
| espressif/esp-sr | 3.0.0 | Espressif-MIT, siehe unten |

### ESP-SR (Aktivierungswort)
ESP-SR steht unter einer abgewandelten MIT-Lizenz: Die Nutzung ist kostenlos, aber nur auf Chips von Espressif erlaubt ("Permission is hereby granted for use on all ESPRESSIF SYSTEMS products"). Das ist keine von der OSI anerkannte Lizenz. ESP-SR wird nur als Abhängigkeit geladen, nicht im Repo mitgeliefert.

Genutzt wird das fertige Modell `wn9_computer_tts` (Aktivierungswort „Computer“). Es wurde mit synthetischen englischen Stimmen trainiert. Beim Flashen schreibt ESP-IDF es in die Partition `model` (siehe `firmware/partitions.csv`).

Einstellungen in `firmware/main/wake.c`: ein Mikrofon plus Lautsprecher-Referenz (Eingangsformat `MR`, Echounterdrückung an, Geräuschunterdrückung aus), Erkennungsmodus `DET_MODE_95`, Schwelle 0,55 (Standard des Modells 0,65), Ende der Frage nach 0,5 s Stille. Mit zwei Mikrofonen, Geräuschunterdrückung und der Standardschwelle wurde das Wort am Gerät nur etwa in jedem zehnten Versuch erkannt.

## Server
Siehe `server/requirements.txt`. Die Lizenzen:

| Paket | Lizenz |
|---|---|
| websockets | BSD-3-Clause |
| onnx-asr | MIT |
| onnxruntime | MIT |
| anthropic | MIT |
| faster-whisper | MIT |
| piper-tts | GPL-3.0 (nur als Abhängigkeit) |
| httpx2 | BSD-3-Clause |
| numpy | BSD-3-Clause |

Modelle, die per Skript geladen werden und nicht im Repo liegen:
- Parakeet TDT 0.6B v3 (ONNX-Export von istupakov): CC-BY-4.0
- Piper-Stimme `de_DE-thorsten-low`: Lizenz laut Modellkarte der Stimme
- Whisper small (wahlweise): MIT
