// Touch-Controller CST816 (Waveshare 1.54). Ausgewertet wird nur "zweimal kurz tippen":
// Der INT-Pin meldet eine Berührung, danach fragt eine Task die Fingerzahl ab, bis der
// Finger wieder weg ist. Zwei kurze Berührungen kurz nacheinander ergeben einen Doppeltipp.
// Die Gestenerkennung des Chips nutzen wir nicht, sie unterscheidet sich je nach Variante.

#include "touch.h"
#include "board.h"

#if BOARD_HAS_TOUCH

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "touch";

#define REG_FINGERS     0x02
#define REG_CHIP_ID     0xA7
#define REG_NO_SLEEP    0xFE      // 1 = nicht selbst schlafen (sonst antwortet er nicht über I2C)
#define TAP_MAX_MS      350       // längere Berührung ist kein Tippen
#define TAP_GAP_MS      450       // höchstens so lange zwischen den beiden Tippern
#define POLL_MS         20

static i2c_master_dev_handle_t s_dev;
static TaskHandle_t s_task;
static volatile bool s_double;

static int read_reg(uint8_t reg)
{
    uint8_t v;
    if (i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, 50) != ESP_OK) {
        return -1;
    }
    return v;
}

static void IRAM_ATTR on_int(void *arg)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    portYIELD_FROM_ISR(woken);
}

static void touch_task(void *arg)
{
    int64_t last_tap_up = 0;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int64_t down = esp_timer_get_time() / 1000;
        if (read_reg(REG_FINGERS) <= 0) {
            continue;                 // Impuls ohne Finger
        }
        // Finger liegt: warten, bis er weg ist (höchstens 2 s)
        int64_t now = down;
        while (now - down < 2000) {
            vTaskDelay(pdMS_TO_TICKS(POLL_MS));
            now = esp_timer_get_time() / 1000;
            if (read_reg(REG_FINGERS) <= 0) {
                break;
            }
        }
        if (now - down <= TAP_MAX_MS) {
            if (last_tap_up && down - last_tap_up <= TAP_GAP_MS) {
                ESP_LOGI(TAG, "Doppeltipp");
                s_double = true;
                last_tap_up = 0;
            } else {
                last_tap_up = now;
            }
        } else {
            last_tap_up = 0;
        }
        ulTaskNotifyTake(pdTRUE, 0);  // Impulse während der Berührung verwerfen
    }
}

esp_err_t touch_init(i2c_master_bus_handle_t bus)
{
    gpio_config_t rst = {.pin_bit_mask = 1ULL << BOARD_TOUCH_RST, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&rst), TAG, "RST");
    gpio_set_level(BOARD_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(BOARD_TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(60));

    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_I2C_ADDR_TOUCH,
        .scl_speed_hz = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &s_dev), TAG, "I2C-Gerät");
    int id = read_reg(REG_CHIP_ID);
    if (id < 0) {
        ESP_LOGW(TAG, "CST816 antwortet nicht");
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t no_sleep[2] = {REG_NO_SLEEP, 1};
    i2c_master_transmit(s_dev, no_sleep, sizeof(no_sleep), 50);
    ESP_LOGI(TAG, "CST816 bereit, Chip-ID 0x%02X", id);

    xTaskCreate(touch_task, "touch", 3072, NULL, 4, &s_task);
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << BOARD_TOUCH_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&in), TAG, "INT");
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    return gpio_isr_handler_add(BOARD_TOUCH_INT, on_int, NULL);
}

bool touch_take_double_tap(void)
{
    bool d = s_double;
    s_double = false;
    return d;
}

#else

esp_err_t touch_init(i2c_master_bus_handle_t bus)
{
    (void)bus;
    return ESP_ERR_NOT_SUPPORTED;
}

bool touch_take_double_tap(void)
{
    return false;
}

#endif
