#!/usr/bin/env python3
"""Wandelt die Gesichtsgrafiken (firmware/assets/face/*.png, 240 x 240, RGBA) in Daten
für das Display um: main/face_data.bin (RGB565, höherwertiges Byte zuerst) und
main/face_layout.h (Lage der Ausschnitte). Beides wird eingecheckt, damit der Build
kein Pillow braucht. Nach Änderungen an den Grafiken neu ausführen:

    python3 tools/face_convert.py
"""
from pathlib import Path

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent.parent
SRC = HERE / "assets" / "face"
OUT_BIN = HERE / "main" / "face_data.bin"
OUT_H = HERE / "main" / "face_layout.h"
SIZE = 240
EYES = ["open", "half", "closed"]
MOUTHS = ["closed", "half", "wide", "o", "mbp", "e"]
# Drehstellungen für den Ruhezustand (assets/face/idle, vollständige Bilder)
TURNS = ["left_15", "left_30", "left_45", "right_15", "right_30", "right_45"]


def load(name: str) -> Image.Image:
    im = Image.open(SRC / f"{name}.png").convert("RGBA")
    return check(im, name)


def check(im: Image.Image, name: str) -> Image.Image:
    if im.size != (SIZE, SIZE):
        raise SystemExit(f"{name}.png ist {im.size}, erwartet {SIZE} x {SIZE}")
    return im


def union_box(names: list[str], margin: int = 1) -> tuple[int, int, int, int]:
    boxes = [load(n).getchannel("A").getbbox() for n in names]
    x0 = max(0, min(b[0] for b in boxes) - margin)
    y0 = max(0, min(b[1] for b in boxes) - margin)
    x1 = min(SIZE, max(b[2] for b in boxes) + margin)
    y1 = min(SIZE, max(b[3] for b in boxes) + margin)
    return x0, y0, x1 - x0, y1 - y0


def rgb565_be(im: Image.Image) -> bytes:
    out = bytearray()
    for r, g, b in im.convert("RGB").getdata():
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out += bytes((v >> 8, v & 0xFF))
    return bytes(out)


def main() -> None:
    base = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 255))
    base.alpha_composite(load("face_base"))
    eye_box = union_box([f"eyes_{e}" for e in EYES])
    mouth_box = union_box([f"mouth_{m}" for m in MOUTHS])

    def frame(layer: str, box) -> bytes:
        x, y, w, h = box
        im = base.copy()
        im.alpha_composite(load(layer))
        return rgb565_be(im.crop((x, y, x + w, y + h)))

    data = bytearray(rgb565_be(base))
    eye_off = len(data)
    for e in EYES:
        data += frame(f"eyes_{e}", eye_box)
    mouth_off = len(data)
    for m in MOUTHS:
        data += frame(f"mouth_{m}", mouth_box)

    # Drehbilder auf Schwarz; gespeichert wird nur der Bereich, der sich bei irgendeinem
    # Drehbild von der Mittelstellung (Grundbild mit offenen Augen, geschlossenem Mund) unterscheidet
    center = base.copy()
    center.alpha_composite(load("eyes_open"))
    center.alpha_composite(load("mouth_closed"))
    turns = []
    for t in TURNS:
        im = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 255))
        im.alpha_composite(check(Image.open(SRC / "idle" / f"turn_{t}.png").convert("RGBA"), t))
        turns.append(im.convert("RGB"))
    boxes = [ImageChops.difference(im, center.convert("RGB")).convert("L").point(lambda v: 255 if v > 4 else 0).getbbox()
             for im in turns]
    tx0, ty0 = min(b[0] for b in boxes), min(b[1] for b in boxes)
    tx1, ty1 = max(b[2] for b in boxes), max(b[3] for b in boxes)
    turn_box = (tx0, ty0, tx1 - tx0, ty1 - ty0)
    turn_off = len(data)
    for im in turns:
        data += rgb565_be(im.crop((tx0, ty0, tx1, ty1)))
    OUT_BIN.write_bytes(data)

    tx, ty, tw, th = turn_box
    ex, ey, ew, eh = eye_box
    mx, my, mw, mh = mouth_box
    OUT_H.write_text(f"""#pragma once
// Erzeugt von tools/face_convert.py aus assets/face/*.png. Nicht von Hand ändern.
// face_data.bin: Grundbild {SIZE} x {SIZE}, dann je Stellung ein Ausschnitt,
// RGB565 mit dem höherwertigen Byte zuerst.

#define FACE_SIZE        {SIZE}
#define FACE_EYES_X      {ex}
#define FACE_EYES_Y      {ey}
#define FACE_EYES_W      {ew}
#define FACE_EYES_H      {eh}
#define FACE_EYES_OFFSET {eye_off}       // Bytes; Reihenfolge: {", ".join(EYES)}
#define FACE_MOUTH_X     {mx}
#define FACE_MOUTH_Y     {my}
#define FACE_MOUTH_W     {mw}
#define FACE_MOUTH_H     {mh}
#define FACE_MOUTH_OFFSET {mouth_off}    // Bytes; Reihenfolge: {", ".join(MOUTHS)}
#define FACE_TURN_X      {tx}
#define FACE_TURN_Y      {ty}
#define FACE_TURN_W      {tw}
#define FACE_TURN_H      {th}
#define FACE_TURN_OFFSET {turn_off}     // Bytes; Reihenfolge: {", ".join(TURNS)}

typedef enum {{ {", ".join(f"FACE_EYES_{e.upper()}" for e in EYES)} }} face_eyes_t;
typedef enum {{ {", ".join(f"FACE_MOUTH_{m.upper()}" for m in MOUTHS)} }} face_mouth_t;
typedef enum {{ {", ".join(f"FACE_TURN_{t.upper()}" for t in TURNS)} }} face_turn_t;
""")
    print(f"{OUT_BIN.name}: {len(data)} Bytes, Augen {eye_box}, Mund {mouth_box}, Drehung {turn_box}")


if __name__ == "__main__":
    main()
