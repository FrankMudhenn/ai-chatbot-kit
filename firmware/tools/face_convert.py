#!/usr/bin/env python3
"""Wandelt die Gesichtsgrafiken (firmware/assets/face/*.png, 240 x 240, RGBA) in Daten
für das Display um: main/face_data.bin (RGB565, höherwertiges Byte zuerst) und
main/face_layout.h (Lage der Ausschnitte). Beides wird eingecheckt, damit der Build
kein Pillow braucht. Nach Änderungen an den Grafiken neu ausführen:

    python3 tools/face_convert.py
"""
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent.parent
SRC = HERE / "assets" / "face"
OUT_BIN = HERE / "main" / "face_data.bin"
OUT_H = HERE / "main" / "face_layout.h"
SIZE = 240
EYES = ["open", "half", "closed"]
MOUTHS = ["closed", "half", "wide", "o", "mbp", "e", "sleep_mid", "sleep_inhale"]
# Aufsteigende "Z" im Schlaf (assets/face/sleep), jedes mit eigenem kleinem Ausschnitt
ZS = ["small", "mid", "high"]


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

    # "Z": je ein eigener Ausschnitt, auf das Grundbild gesetzt (liegt neben dem Gesicht)
    z_boxes = []
    for z in ZS:
        layer = check(Image.open(SRC / "sleep" / f"z_{z}.png").convert("RGBA"), z)
        x0, y0, x1, y1 = layer.getchannel("A").getbbox()
        box = (max(0, x0 - 1), max(0, y0 - 1), min(SIZE, x1 + 1), min(SIZE, y1 + 1))
        im = base.copy()
        im.alpha_composite(layer)
        z_boxes.append((box[0], box[1], box[2] - box[0], box[3] - box[1], len(data)))
        data += rgb565_be(im.crop(box))
    OUT_BIN.write_bytes(data)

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

// Aufsteigende "Z" im Schlaf: x, y, w, h, Offset in Bytes; Reihenfolge: {", ".join(ZS)}
#define FACE_Z_COUNT     {len(ZS)}
#define FACE_Z_RECTS     {{ {", ".join("{%d, %d, %d, %d, %d}" % b for b in z_boxes)} }}

typedef enum {{ {", ".join(f"FACE_EYES_{e.upper()}" for e in EYES)} }} face_eyes_t;
typedef enum {{ {", ".join(f"FACE_MOUTH_{m.upper()}" for m in MOUTHS)} }} face_mouth_t;
""")
    print(f"{OUT_BIN.name}: {len(data)} Bytes, Augen {eye_box}, Mund {mouth_box}, Z {z_boxes}")


if __name__ == "__main__":
    main()
