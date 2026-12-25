#pragma once
#include <stdint.h>

#define FONT_W 5
#define FONT_H 7

// Liefert 7 Zeilen zu je 5 Bit (Bit 4 = linkes Pixel) für ein Zeichen.
// Kleinbuchstaben werden als Großbuchstaben dargestellt, Unbekanntes als '?'.
const uint8_t *font5x7_glyph(char c);
