#pragma once
// Erzeugt von tools/face_convert.py aus assets/face/*.png. Nicht von Hand ändern.
// face_data.bin: Grundbild 240 x 240, dann je Stellung ein Ausschnitt,
// RGB565 mit dem höherwertigen Byte zuerst.

#define FACE_SIZE        240
#define FACE_EYES_X      77
#define FACE_EYES_Y      89
#define FACE_EYES_W      86
#define FACE_EYES_H      16
#define FACE_EYES_OFFSET 115200       // Bytes; Reihenfolge: open, half, closed
#define FACE_MOUTH_X     94
#define FACE_MOUTH_Y     136
#define FACE_MOUTH_W     52
#define FACE_MOUTH_H     27
#define FACE_MOUTH_OFFSET 123456    // Bytes; Reihenfolge: closed, half, wide, o, mbp, e, sleep_mid, sleep_inhale

// Aufsteigende "Z" im Schlaf: x, y, w, h, Offset in Bytes; Reihenfolge: small, mid, high
#define FACE_Z_COUNT     3
#define FACE_Z_RECTS     { {180, 85, 14, 16, 145920}, {189, 60, 18, 21, 146368}, {202, 29, 21, 23, 147124} }

typedef enum { FACE_EYES_OPEN, FACE_EYES_HALF, FACE_EYES_CLOSED } face_eyes_t;
typedef enum { FACE_MOUTH_CLOSED, FACE_MOUTH_HALF, FACE_MOUTH_WIDE, FACE_MOUTH_O, FACE_MOUTH_MBP, FACE_MOUTH_E, FACE_MOUTH_SLEEP_MID, FACE_MOUTH_SLEEP_INHALE } face_mouth_t;
