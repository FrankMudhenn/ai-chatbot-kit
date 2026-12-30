#pragma once
#include <stdbool.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

// Touch-Controller (nur Boards mit BOARD_HAS_TOUCH). Erkennt zweimal kurz Tippen.
esp_err_t touch_init(i2c_master_bus_handle_t bus);
// true, wenn seit dem letzten Aufruf doppelt getippt wurde
bool touch_take_double_tap(void);
