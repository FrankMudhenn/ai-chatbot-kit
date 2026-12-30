# Digitalmoderator

Gesichtsgrafiken für die Anzeige auf dem Waveshare ESP32-S3-Touch-LCD-1.54 (240 x 240).

The graphical assets were created using OpenAI's image generation tools and are inspired
by 1980s low-poly CGI aesthetics. Eigenständige Figur, keine Nachbildung einer bekannten Figur.

Alle Ebenen sind 240 x 240 Pixel, RGBA, deckungsgleich bei (0, 0):

- `face_base.png`: Gesicht ohne Augen und Mund
- `eyes_open.png`, `eyes_half.png`, `eyes_closed.png`
- `mouth_closed.png`, `mouth_half.png`, `mouth_wide.png` (folgen dem Pegel), dazu
  `mouth_o.png`, `mouth_e.png`, `mouth_mbp.png` als Abwechslung

Schlaf (aus dem Schlaf-Paket des Grafikers): `mouth_sleep_mid.png` und `mouth_sleep_inhale.png`
sind zusätzliche Mundstellungen zum Atmen, `sleep/z_small/mid/high.png` die aufsteigenden „Z“.
Einschlafen: offen 400 ms, halb 600 ms, zu 1000 ms. Atmen: Ruhe 1000, halb 600, einatmen 1000,
halb 600 ms. „Z“: 450, 450, 550 ms, dann 3 bis 8 s Pause. Im Schlaf dimmt die Firmware das Display stark (15 %, quadratisch also etwa 2 % Tastgrad).

Nach Änderungen `python3 tools/face_convert.py` im Ordner `firmware` ausführen (braucht
Pillow). Das erzeugt `main/face_data.bin` und `main/face_layout.h`.
