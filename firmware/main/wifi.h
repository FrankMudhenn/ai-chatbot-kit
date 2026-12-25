#pragma once
#include <stdbool.h>
#include "esp_err.h"

// WLAN-Station mit automatischem Wiederverbinden (Wartezeit wächst bis 30 s).
esp_err_t wifi_start(void);
bool wifi_is_connected(void);
int wifi_rssi(void);               // dBm, 0 wenn nicht verbunden
const char *wifi_ip(void);         // eigene IP als Text, "" wenn nicht verbunden
