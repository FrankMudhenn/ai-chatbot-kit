#pragma once
// Update über WLAN vom eigenen Server (GET /firmware.bin mit Geräte-Token).
#include <stdbool.h>

// Neue Firmware gilt als gut, sobald sie den Server erreicht hat. Bis dahin
// kehrt der Bootloader bei einem Neustart zur alten Firmware zurück.
void ota_mark_valid(void);

// Startet das Update in einer eigenen Task. Bei Erfolg Neustart, sonst false über ota_failed().
void ota_start(void);
bool ota_running(void);
int ota_progress(void);     // 0..100, -1 = unbekannt
bool ota_failed(void);      // liest und löscht den Fehlerstatus
