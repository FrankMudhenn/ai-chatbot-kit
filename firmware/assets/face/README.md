# Digitalmoderator

Gesichtsgrafiken für die Anzeige auf dem Waveshare ESP32-S3-Touch-LCD-1.54 (240 x 240).

The graphical assets were created using OpenAI's image generation tools and are inspired
by 1980s low-poly CGI aesthetics. Eigenständige Figur, keine Nachbildung einer bekannten Figur.

Alle Ebenen sind 240 x 240 Pixel, RGBA, deckungsgleich bei (0, 0):

- `face_base.png`: Gesicht ohne Augen und Mund
- `eyes_open.png`, `eyes_half.png`, `eyes_closed.png`
- `mouth_closed.png`, `mouth_half.png`, `mouth_wide.png` (folgen dem Pegel), dazu
  `mouth_o.png`, `mouth_e.png`, `mouth_mbp.png` als Abwechslung

Ruhezustand (`idle/`): vollständige Bilder mit gedrehtem Kopf, `turn_left_15/30/45.png` und
`turn_right_15/30/45.png` (Richtung bezogen auf den Bildschirm). Die Mittelstellung ist das
Grundbild mit offenen Augen und geschlossenem Mund. Ablauf je Blick: 15, 30, 45 (850 ms), 30, 15,
Mitte, sonst je 130 ms.

Nach Änderungen `python3 tools/face_convert.py` im Ordner `firmware` ausführen (braucht
Pillow). Das erzeugt `main/face_data.bin` und `main/face_layout.h`.
