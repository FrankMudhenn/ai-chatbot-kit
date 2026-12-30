#pragma once
#include <stdint.h>
#include "esp_err.h"

// RGB565-Farben
#define COLOR_BLACK 0x0000
#define COLOR_WHITE 0xFFFF
#define COLOR_RED   0xF800
#define COLOR_GREEN 0x07E0
#define COLOR_BLUE  0x001F
#define COLOR_GRAY  0x7BEF
#define COLOR_DGRAY 0x31A6
#define COLOR_YELLOW 0xFFE0

esp_err_t display_init(void);
int display_width(void);
int display_height(void);

// Alle Zeichenfunktionen sind threadsicher und kehren erst zurück,
// wenn die Daten zum Display übertragen sind.
void display_fill_rect(int x, int y, int w, int h, uint16_t color);
void display_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);
// Zeichnet einen Bildausschnitt. src: RGB565 mit dem höherwertigen Byte zuerst (wie es das
// Display erwartet), stride: Pixel je Zeile in src. Darf im Flash liegen, auch unausgerichtet.
void display_image(int x, int y, int w, int h, const void *src, int stride);

// Hintergrundlicht 0..100 %, mit fade_ms > 0 als sanfter Übergang (kehrt sofort zurück)
void display_set_brightness(int percent, int fade_ms);
void display_log_brightness(void);
