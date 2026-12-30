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
#define FACE_MOUTH_OFFSET 123456    // Bytes; Reihenfolge: closed, half, wide, o, mbp, e
#define FACE_TURN_X      0
#define FACE_TURN_Y      0
#define FACE_TURN_W      240
#define FACE_TURN_H      240
#define FACE_TURN_OFFSET 140304     // Bytes; Reihenfolge: left_15, left_30, left_45, right_15, right_30, right_45

typedef enum { FACE_EYES_OPEN, FACE_EYES_HALF, FACE_EYES_CLOSED } face_eyes_t;
typedef enum { FACE_MOUTH_CLOSED, FACE_MOUTH_HALF, FACE_MOUTH_WIDE, FACE_MOUTH_O, FACE_MOUTH_MBP, FACE_MOUTH_E } face_mouth_t;
typedef enum { FACE_TURN_LEFT_15, FACE_TURN_LEFT_30, FACE_TURN_LEFT_45, FACE_TURN_RIGHT_15, FACE_TURN_RIGHT_30, FACE_TURN_RIGHT_45 } face_turn_t;
