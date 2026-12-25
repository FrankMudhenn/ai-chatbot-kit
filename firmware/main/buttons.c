#include "buttons.h"

#include "board.h"
#include "esp_log.h"
#include "freertos/task.h"

static const char *TAG = "buttons";

static const struct {
    const char *name;
    gpio_num_t gpio;
} s_pins[BTN_COUNT] = {
    [BTN_BOOT] = {"BOOT", BOARD_BTN_BOOT},
    [BTN_UP]   = {"UP",   BOARD_BTN_UP},
    [BTN_DOWN] = {"DOWN", BOARD_BTN_DOWN},
};

const char *buttons_name(button_id_t id)
{
    return id < BTN_COUNT ? s_pins[id].name : "?";
}

static void button_task(void *arg)
{
    QueueHandle_t events = arg;
    bool pressed[BTN_COUNT] = {0};
    int stable[BTN_COUNT] = {0};

    // alle 10 ms abfragen, neuer Zustand gilt nach 3 gleichen Messungen
    while (true) {
        for (int i = 0; i < BTN_COUNT; i++) {
            bool now = gpio_get_level(s_pins[i].gpio) == 0;
            if (now == pressed[i]) {
                stable[i] = 0;
                continue;
            }
            if (++stable[i] >= 3) {
                pressed[i] = now;
                stable[i] = 0;
                ESP_LOGI(TAG, "%s %s", s_pins[i].name, now ? "gedrückt" : "losgelassen");
                button_event_t ev = {.id = i, .pressed = now};
                xQueueSend(events, &ev, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void buttons_start(QueueHandle_t events)
{
    uint64_t mask = 0;
    for (int i = 0; i < BTN_COUNT; i++) {
        mask |= 1ULL << s_pins[i].gpio;
    }
    gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    xTaskCreate(button_task, "buttons", 3072, events, 5, NULL);
}
