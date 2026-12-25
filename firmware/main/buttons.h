#pragma once
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum {
    BTN_BOOT,
    BTN_UP,
    BTN_DOWN,
    BTN_COUNT,
} button_id_t;

typedef struct {
    button_id_t id;
    bool pressed;
} button_event_t;

// Startet eine Task, die die Tasten entprellt und Ereignisse in die Queue legt.
void buttons_start(QueueHandle_t events);
const char *buttons_name(button_id_t id);
