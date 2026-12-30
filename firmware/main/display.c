#include "display.h"

#include <string.h>
#include "board.h"
#include "font5x7.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "display";

#define LCD_HOST       SPI2_HOST
#define BUF_LINES      16
#define BUF_PIXELS     (BOARD_LCD_W * BUF_LINES)

static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_lock;      // ein Zeichenvorgang zur Zeit
static SemaphoreHandle_t s_done;      // SPI-Übertragung fertig
static uint16_t *s_buf;               // DMA-fähiger Puffer

// Hintergrundlicht per PWM (LEDC), damit es sich dimmen lässt
#define BL_MODE    LEDC_LOW_SPEED_MODE
#define BL_CHANNEL LEDC_CHANNEL_0
#define BL_RES     LEDC_TIMER_10_BIT
#define BL_MAX     ((1 << 10) - 1)

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &woken);
    return woken == pdTRUE;
}

// Das Display erwartet das höherwertige Byte zuerst.
static inline uint16_t swap16(uint16_t c)
{
    return (uint16_t)((c >> 8) | (c << 8));
}

// Überträgt s_buf in das Rechteck und wartet auf das Ende.
static void blit(int x, int y, int w, int h)
{
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, s_buf));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

esp_err_t display_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_done = xSemaphoreCreateBinary();
    s_buf = heap_caps_malloc(BUF_PIXELS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(s_lock && s_done && s_buf, ESP_ERR_NO_MEM, TAG, "kein Speicher");

    // Hintergrundlicht erst nach dem Initialisieren einschalten
    gpio_config_t bl = {
        .pin_bit_mask = 1ULL << BOARD_LCD_BL,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl), TAG, "Backlight-GPIO");
    gpio_set_level(BOARD_LCD_BL, !BOARD_LCD_BL_ON);

    spi_bus_config_t bus = {
        .sclk_io_num = BOARD_LCD_SCK,
        .mosi_io_num = BOARD_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BUF_PIXELS * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "SPI-Bus");

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = BOARD_LCD_CS,
        .dc_gpio_num = BOARD_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = BOARD_LCD_PCLK_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_trans_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io), TAG, "Panel-IO");

    esp_lcd_panel_dev_config_t dev_cfg = {
        .reset_gpio_num = BOARD_LCD_RST,
        .rgb_ele_order = BOARD_LCD_BGR ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &dev_cfg, &s_panel), TAG, "ST7789");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "Reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "Init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, BOARD_LCD_INVERT), TAG, "Invert");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, BOARD_LCD_SWAP_XY), TAG, "Swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, BOARD_LCD_MIRROR_X, BOARD_LCD_MIRROR_Y), TAG, "Mirror");

    display_fill_rect(0, 0, BOARD_LCD_W, BOARD_LCD_H, COLOR_BLACK);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "Display an");

    // Hintergrundlicht an, ab jetzt über LEDC (übernimmt den Pin vom GPIO)
    ledc_timer_config_t timer = {
        .speed_mode = BL_MODE,
        .duty_resolution = BL_RES,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 20000,             // oberhalb des Hörbaren, kein Fiepen
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "LEDC-Timer");
    ledc_channel_config_t ch = {
        .gpio_num = BOARD_LCD_BL,
        .speed_mode = BL_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = LEDC_TIMER_0,
        .duty = BL_MAX,
        .flags.output_invert = BOARD_LCD_BL_ON ? 0 : 1,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "LEDC-Kanal");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "LEDC-Fade");

    ESP_LOGI(TAG, "ST7789 bereit, %dx%d", BOARD_LCD_W, BOARD_LCD_H);
    return ESP_OK;
}

int display_width(void)  { return BOARD_LCD_W; }
int display_height(void) { return BOARD_LCD_H; }

void display_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int lines_per_chunk = BUF_PIXELS / w;
    if (lines_per_chunk > h) {
        lines_per_chunk = h;
    }
    uint16_t c = swap16(color);
    for (int i = 0; i < w * lines_per_chunk; i++) {
        s_buf[i] = c;
    }
    for (int row = 0; row < h; row += lines_per_chunk) {
        int n = (h - row < lines_per_chunk) ? h - row : lines_per_chunk;
        blit(x, y + row, w, n);
    }
    xSemaphoreGive(s_lock);
}

void display_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    const int cw = (FONT_W + 1) * scale;   // eine Spalte Abstand
    const int ch = FONT_H * scale;
    if (cw * ch > BUF_PIXELS) {
        return;
    }
    uint16_t f = swap16(fg), b = swap16(bg);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (; *s && x + cw <= BOARD_LCD_W; s++, x += cw) {
        const uint8_t *g = font5x7_glyph(*s);
        for (int py = 0; py < ch; py++) {
            uint8_t bits = g[py / scale];
            for (int px = 0; px < cw; px++) {
                int col = px / scale;
                bool on = col < FONT_W && (bits & (0x10 >> col));
                s_buf[py * cw + px] = on ? f : b;
            }
        }
        blit(x, y, cw, ch);
    }
    xSemaphoreGive(s_lock);
}

void display_image(int x, int y, int w, int h, const void *src, int stride)
{
    if (w <= 0 || h <= 0 || w > BOARD_LCD_W) {
        return;
    }
    const uint8_t *p = src;
    const int rows = BUF_PIXELS / w;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int row = 0; row < h; row += rows) {
        int n = h - row < rows ? h - row : rows;
        for (int i = 0; i < n; i++) {
            // aus dem Flash in den DMA-fähigen Puffer kopieren
            memcpy(s_buf + i * w, p + ((size_t)(row + i) * stride) * 2, (size_t)w * 2);
        }
        blit(x, y + row, w, n);
    }
    xSemaphoreGive(s_lock);
}

void display_set_brightness(int percent, int fade_ms)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    // Das Auge nimmt Helligkeit etwa logarithmisch wahr: Prozent quadratisch auf den
    // Tastgrad abbilden, sonst wirkt 60 % fast wie 100 %
    uint32_t duty = (uint32_t)BL_MAX * percent * percent / 10000;
    ledc_fade_stop(BL_MODE, BL_CHANNEL);   // laufenden Übergang abbrechen statt darauf zu warten
    esp_err_t err;
    if (fade_ms > 0) {
        err = ledc_set_fade_time_and_start(BL_MODE, BL_CHANNEL, duty, fade_ms, LEDC_FADE_NO_WAIT);
    } else {
        err = ledc_set_duty_and_update(BL_MODE, BL_CHANNEL, duty, 0);
    }
    ESP_LOGI(TAG, "Licht %d %% (Tastgrad %lu/%d, vorher %lu): %s", percent, (unsigned long)duty, BL_MAX,
             (unsigned long)ledc_get_duty(BL_MODE, BL_CHANNEL), esp_err_to_name(err));
}

void display_log_brightness(void)
{
    ESP_LOGI(TAG, "Licht jetzt: Tastgrad %lu/%d", (unsigned long)ledc_get_duty(BL_MODE, BL_CHANNEL), BL_MAX);
}
