// Etappe 1: Hardware prüfen.
// - Speicher melden (Flash, PSRAM)
// - I2C-Bus nach den Audio-Codecs absuchen
// - Testbild auf dem Display: Farbbalken, Text, Ausrichtung
// - Tasten BOOT, UP, DOWN im Log und auf dem Display anzeigen

#include <stdio.h>
#include "board.h"
#include "display.h"
#include "driver/i2c_master.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "etappe1";

// ---------- Speicher ----------

static void report_memory(void)
{
    uint32_t flash = 0;
    esp_flash_get_physical_size(NULL, &flash);
    ESP_LOGI(TAG, "Flash: %lu MB", (unsigned long)(flash / (1024 * 1024)));
    ESP_LOGI(TAG, "PSRAM: %u MB", (unsigned)(esp_psram_get_size() / (1024 * 1024)));
}

// ---------- Verstärker aus ----------

static void amp_off(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOARD_PA_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    gpio_set_level(BOARD_PA_EN, !BOARD_PA_ON);
    ESP_LOGI(TAG, "Verstärker aus (GPIO %d)", BOARD_PA_EN);
}

// ---------- I2C-Scan ----------

typedef struct {
    bool es8311;
    bool es7210;
    char found[64];   // gefundene Adressen als Text
} i2c_result_t;

static i2c_result_t i2c_scan(void)
{
    i2c_result_t r = {0};
    i2c_master_bus_config_t cfg = {
        .i2c_port = -1,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_new_master_bus(&cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C-Bus nicht startbar: %s", esp_err_to_name(err));
        snprintf(r.found, sizeof(r.found), "BUSFEHLER");
        return r;
    }

    int len = 0;
    for (uint16_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "I2C-Gerät gefunden: 0x%02X", addr);
            if (len < (int)sizeof(r.found) - 4) {
                len += snprintf(r.found + len, sizeof(r.found) - len, "%02X ", addr);
            }
            r.es8311 |= addr == BOARD_I2C_ADDR_ES8311;
            r.es7210 |= addr == BOARD_I2C_ADDR_ES7210;
        }
    }
    if (len == 0) {
        snprintf(r.found, sizeof(r.found), "KEINE");
    }
    ESP_LOGI(TAG, "ES8311 (0x%02X): %s", BOARD_I2C_ADDR_ES8311, r.es8311 ? "gefunden" : "FEHLT");
    ESP_LOGI(TAG, "ES7210 (0x%02X): %s", BOARD_I2C_ADDR_ES7210, r.es7210 ? "gefunden" : "FEHLT");
    // Bus bleibt bestehen, ab Etappe 2 nutzt ihn der Codec-Treiber.
    return r;
}

// ---------- Tasten ----------

typedef struct {
    const char *name;
    gpio_num_t gpio;
    bool pressed;
    int stable_count;
    int presses;
} button_t;

static button_t s_buttons[] = {
    {.name = "BOOT", .gpio = BOARD_BTN_BOOT},
    {.name = "UP",   .gpio = BOARD_BTN_UP},
    {.name = "DOWN", .gpio = BOARD_BTN_DOWN},
};
#define NUM_BUTTONS (sizeof(s_buttons) / sizeof(s_buttons[0]))

static QueueHandle_t s_btn_events;   // Index der Taste, deren Zustand sich geändert hat

static void button_task(void *arg)
{
    uint64_t mask = 0;
    for (int i = 0; i < NUM_BUTTONS; i++) {
        mask |= 1ULL << s_buttons[i].gpio;
    }
    gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));

    // alle 10 ms abfragen, Zustand gilt nach 3 gleichen Messungen
    while (true) {
        for (int i = 0; i < NUM_BUTTONS; i++) {
            button_t *b = &s_buttons[i];
            bool now = gpio_get_level(b->gpio) == 0;
            if (now == b->pressed) {
                b->stable_count = 0;
                continue;
            }
            if (++b->stable_count >= 3) {
                b->pressed = now;
                b->stable_count = 0;
                if (now) {
                    b->presses++;
                }
                ESP_LOGI(TAG, "Taste %s %s", b->name, now ? "gedrückt" : "losgelassen");
                xQueueSend(s_btn_events, &i, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ---------- Testbild ----------

#define S 2                       // Textgröße
#define CH_W ((5 + 1) * S)
#define BTN_Y 170
#define BTN_W 96
#define BTN_H 36

static void draw_button(int i)
{
    const button_t *b = &s_buttons[i];
    int x = 8 + i * (BTN_W + 8);
    uint16_t bg = b->pressed ? COLOR_GREEN : COLOR_DGRAY;
    uint16_t fg = b->pressed ? COLOR_BLACK : COLOR_WHITE;
    display_fill_rect(x, BTN_Y, BTN_W, BTN_H, bg);
    int len = 0;
    while (b->name[len]) {
        len++;
    }
    display_text(x + (BTN_W - len * CH_W) / 2, BTN_Y + (BTN_H - 7 * S) / 2, b->name, fg, bg, S);

    char cnt[12];
    snprintf(cnt, sizeof(cnt), "%dX", b->presses);
    display_fill_rect(x, BTN_Y + BTN_H + 6, BTN_W, 7 * S, COLOR_BLACK);
    display_text(x + 4, BTN_Y + BTN_H + 6, cnt, COLOR_GRAY, COLOR_BLACK, S);
}

static void draw_test_screen(const i2c_result_t *r)
{
    const int w = display_width();

    // Titel oben links: ist er lesbar, stimmen Ausrichtung und Spiegelung.
    display_text(4, 4, "OBEN LINKS", COLOR_WHITE, COLOR_BLACK, S);
    // Gelbe Markierung oben rechts
    display_fill_rect(w - 16, 0, 16, 16, COLOR_YELLOW);

    // Farbbalken mit Beschriftung
    static const struct { const char *name; uint16_t bg, fg; } bars[] = {
        {"ROT",   COLOR_RED,   COLOR_WHITE},
        {"GRUEN", COLOR_GREEN, COLOR_BLACK},
        {"BLAU",  COLOR_BLUE,  COLOR_WHITE},
        {"WEISS", COLOR_WHITE, COLOR_BLACK},
    };
    const int bw = w / 4, by = 24, bh = 40;
    for (int i = 0; i < 4; i++) {
        display_fill_rect(i * bw, by, bw, bh, bars[i].bg);
        display_text(i * bw + 6, by + (bh - 7 * S) / 2, bars[i].name, bars[i].fg, bars[i].bg, S);
    }

    // I2C-Ergebnis
    char line[80];
    snprintf(line, sizeof(line), "I2C: %s", r->found);
    display_text(4, 76, line, COLOR_WHITE, COLOR_BLACK, S);
    display_text(4, 98, r->es8311 ? "ES8311 18: OK" : "ES8311 18: FEHLT",
                 r->es8311 ? COLOR_GREEN : COLOR_RED, COLOR_BLACK, S);
    display_text(4, 120, r->es7210 ? "ES7210 41: OK" : "ES7210 41: FEHLT",
                 r->es7210 ? COLOR_GREEN : COLOR_RED, COLOR_BLACK, S);

    display_text(4, 148, "TASTEN:", COLOR_WHITE, COLOR_BLACK, S);
    for (int i = 0; i < NUM_BUTTONS; i++) {
        draw_button(i);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Etappe 1: Hardwaretest");
    report_memory();
    amp_off();
    i2c_result_t r = i2c_scan();

    ESP_ERROR_CHECK(display_init());
    draw_test_screen(&r);

    s_btn_events = xQueueCreate(8, sizeof(int));
    xTaskCreate(button_task, "buttons", 3072, NULL, 5, NULL);

    int idx;
    while (true) {
        if (xQueueReceive(s_btn_events, &idx, portMAX_DELAY)) {
            draw_button(idx);
        }
    }
}
