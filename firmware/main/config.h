#pragma once
// Einstellungen des Geräts im NVS (Namensraum "config"). Ohne Eintrag gelten die Werte
// aus firmware/secrets.env, falls beim Bauen vorhanden, sonst leere Werte.
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    char ssid[33];
    char password[65];
    char server_url[128];
    char token[96];
} device_config_t;

esp_err_t config_init(void);                 // NVS einrichten und Einstellungen laden
const device_config_t *config_get(void);
bool config_complete(void);                  // WLAN-Name und Server vorhanden
esp_err_t config_save(const device_config_t *cfg);

// Einrichtung beim nächsten Start anfordern (übersteht esp_restart)
void config_request_setup(void);
bool config_setup_requested(void);           // liest und löscht die Anforderung
