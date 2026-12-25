#pragma once
// Bildschirm des Sprachassistenten: Statusleiste, Zustand mit Symbol, Frage und Antwort.
// Alle Funktionen nur aus einer Task aufrufen (der Hauptschleife).
#include <stdbool.h>

typedef enum {
    UI_READY,
    UI_LISTENING,
    UI_THINKING,
    UI_SPEAKING,
    UI_ERROR,
} ui_mode_t;

void ui_init(void);
void ui_set_mode(ui_mode_t mode, const char *detail);   // detail: zweite Zeile, darf NULL sein
void ui_set_status(bool wifi, int rssi, bool server, int ping_ms, int volume);
void ui_set_level(int level);                            // 0..100, Pegel für die Animation
void ui_clear_text(void);
void ui_add_question(const char *utf8);
void ui_append_answer(const char *utf8);
void ui_tick(void);                                      // etwa alle 50 ms aufrufen
