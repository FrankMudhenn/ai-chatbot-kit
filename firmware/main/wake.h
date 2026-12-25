#pragma once
// Aktivierungswort "Computer" und Sprachpausen-Erkennung mit Espressif ESP-SR.
// ESP-SR steht unter einer eigenen Lizenz (nur für Espressif-Chips), siehe docs/.
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t wake_init(void);

// Mikrofondaten (stereo, 16 kHz, 16 Bit, L/R verschränkt) einspeisen. Aus der Aufnahme-Task aufrufen.
void wake_feed(const int16_t *stereo, int frames);

// true, wenn seit dem letzten Aufruf das Aktivierungswort erkannt wurde
bool wake_take_detected(void);

// Zuhören nach dem Aktivierungswort: wake_listen_start() beim Beginn der Aufnahme,
// danach regelmäßig wake_listen_poll(): 0 = weiter, 1 = Pause nach Sprache (abschicken),
// 2 = gar nicht gesprochen (verwerfen)
void wake_listen_start(int64_t now_ms);
int wake_listen_poll(int64_t now_ms);
