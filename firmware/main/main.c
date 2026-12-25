// Etappe 2: Ton.
// BOOT: Testton, danach 3 Sekunden Aufnahme und Wiedergabe.
// UP/DOWN: Lautstärke. Das Display zeigt Zustand, Lautstärke und Mikrofonpegel.

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "board.h"
#include "buttons.h"
#include "display.h"
#include "driver/i2c_master.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "etappe2";

#define TONE_HZ        440
#define TONE_MS        1000
#define TONE_AMPLITUDE 0.25f     // Anteil von Vollaussteuerung
#define REC_SECONDS    3
#define REC_FRAMES     (AUDIO_SAMPLE_RATE * REC_SECONDS)
#define CHUNK_FRAMES   320       // 20 ms
#define VOLUME_START   50        // ca. -25 dB, bewusst leise
#define VOLUME_STEP    10

#define S 2
#define CH_W ((5 + 1) * S)

static QueueHandle_t s_audio_cmd;   // BOOT gedrückt -> Testablauf starten
static QueueHandle_t s_ui_events;   // Tasten und Meldungen der Audio-Task
static int16_t *s_rec;              // Aufnahmepuffer im PSRAM

typedef enum { UI_BUTTON, UI_STATE, UI_LEVELS } ui_kind_t;
typedef struct {
    ui_kind_t kind;
    union {
        button_event_t button;
        const char *state;
        struct { float rms_db[2]; float peak[2]; } levels;
    };
} ui_event_t;

static void ui_post_state(const char *state)
{
    ui_event_t ev = {.kind = UI_STATE, .state = state};
    xQueueSend(s_ui_events, &ev, portMAX_DELAY);
}

// ---------- Audio-Task ----------

static void play_tone(void)
{
    static int16_t buf[CHUNK_FRAMES * 2];
    const int total = AUDIO_SAMPLE_RATE * TONE_MS / 1000;
    const int fade = AUDIO_SAMPLE_RATE / 100;   // 10 ms ein- und ausblenden gegen Knacken
    for (int done = 0; done < total; done += CHUNK_FRAMES) {
        int n = total - done < CHUNK_FRAMES ? total - done : CHUNK_FRAMES;
        for (int i = 0; i < n; i++) {
            int k = done + i;
            float env = 1.0f;
            if (k < fade) {
                env = (float)k / fade;
            } else if (k > total - fade) {
                env = (float)(total - k) / fade;
            }
            float v = sinf(2.0f * (float)M_PI * TONE_HZ * k / AUDIO_SAMPLE_RATE);
            int16_t s = (int16_t)(v * env * TONE_AMPLITUDE * 32767.0f);
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        audio_write(buf, n);
    }
}

static void record(void)
{
    for (int done = 0; done < REC_FRAMES; done += CHUNK_FRAMES) {
        audio_read(s_rec + done * 2, CHUNK_FRAMES);
    }
}

// Pegel je Kanal messen und den lauteren Kanal für die Wiedergabe wählen.
static int analyse(void)
{
    double sum[2] = {0};
    int peak[2] = {0};
    for (int i = 0; i < REC_FRAMES; i++) {
        for (int c = 0; c < 2; c++) {
            int v = s_rec[2 * i + c];
            sum[c] += (double)v * v;
            if (abs(v) > peak[c]) {
                peak[c] = abs(v);
            }
        }
    }
    ui_event_t ev = {.kind = UI_LEVELS};
    for (int c = 0; c < 2; c++) {
        double rms = sqrt(sum[c] / REC_FRAMES);
        ev.levels.rms_db[c] = rms > 0 ? 20.0f * log10f((float)(rms / 32768.0)) : -99.0f;
        ev.levels.peak[c] = 100.0f * peak[c] / 32768.0f;
    }
    ESP_LOGI(TAG, "Aufnahme: L %.1f dBFS (Spitze %.0f%%), R %.1f dBFS (Spitze %.0f%%)",
             ev.levels.rms_db[0], ev.levels.peak[0], ev.levels.rms_db[1], ev.levels.peak[1]);
    xQueueSend(s_ui_events, &ev, portMAX_DELAY);
    return ev.levels.rms_db[1] > ev.levels.rms_db[0] ? 1 : 0;
}

static void play_recording(int channel)
{
    static int16_t buf[CHUNK_FRAMES * 2];
    for (int done = 0; done < REC_FRAMES; done += CHUNK_FRAMES) {
        for (int i = 0; i < CHUNK_FRAMES; i++) {
            int16_t s = s_rec[2 * (done + i) + channel];
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        audio_write(buf, CHUNK_FRAMES);
    }
}

static void audio_task(void *arg)
{
    int dummy;
    while (true) {
        xQueueReceive(s_audio_cmd, &dummy, portMAX_DELAY);
        ESP_LOGI(TAG, "Testton %d Hz", TONE_HZ);
        ui_post_state("TESTTON");
        play_tone();
        vTaskDelay(pdMS_TO_TICKS(300));

        ESP_LOGI(TAG, "Aufnahme %d s", REC_SECONDS);
        ui_post_state("SPRICH JETZT");
        record();
        int ch = analyse();

        ESP_LOGI(TAG, "Wiedergabe, Kanal %s", ch ? "R" : "L");
        ui_post_state("WIEDERGABE");
        play_recording(ch);
        ui_post_state("BEREIT");
        xQueueReset(s_audio_cmd);   // während des Ablaufs gedrückte BOOT-Tasten verwerfen
    }
}

// ---------- Anzeige ----------

static void show_line(int y, const char *text, uint16_t color, int scale)
{
    display_fill_rect(0, y, display_width(), 7 * scale, COLOR_BLACK);
    display_text(4, y, text, color, COLOR_BLACK, scale);
}

static void show_volume(int volume)
{
    char line[32];
    snprintf(line, sizeof(line), "LAUTSTAERKE: %d", volume);
    show_line(96, line, COLOR_WHITE, S);
}

// ---------- Start ----------

static i2c_master_bus_handle_t i2c_init(void)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = -1,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &bus));
    ESP_LOGI(TAG, "ES8311: %s, ES7210: %s",
             i2c_master_probe(bus, BOARD_I2C_ADDR_ES8311, 50) == ESP_OK ? "da" : "FEHLT",
             i2c_master_probe(bus, BOARD_I2C_ADDR_ES7210, 50) == ESP_OK ? "da" : "FEHLT");
    return bus;
}

void app_main(void)
{
    ESP_LOGI(TAG, "Etappe 2: Ton");
    ESP_ERROR_CHECK(display_init());
    display_text(4, 4, "ETAPPE 2: TON", COLOR_WHITE, COLOR_BLACK, S);
    show_line(40, "START...", COLOR_YELLOW, 3);

    i2c_master_bus_handle_t bus = i2c_init();
    if (audio_init(bus) != ESP_OK) {
        show_line(40, "AUDIOFEHLER", COLOR_RED, 3);
        ESP_LOGE(TAG, "Audio konnte nicht gestartet werden");
        return;
    }
    int volume = VOLUME_START;
    audio_set_volume(volume);

    s_rec = heap_caps_malloc(REC_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_rec) {
        show_line(40, "KEIN PSRAM", COLOR_RED, 3);
        return;
    }

    s_audio_cmd = xQueueCreate(1, sizeof(int));
    s_ui_events = xQueueCreate(8, sizeof(ui_event_t));
    xTaskCreate(audio_task, "audio", 4096, NULL, 6, NULL);

    // Tasten-Ereignisse in die UI-Queue umleiten
    QueueHandle_t btn_q = xQueueCreate(8, sizeof(button_event_t));
    buttons_start(btn_q);

    show_line(40, "BEREIT", COLOR_GREEN, 3);
    show_volume(volume);
    show_line(200, "BOOT=TEST UP/DOWN=LAUT", COLOR_GRAY, S);

    while (true) {
        button_event_t b;
        if (xQueueReceive(btn_q, &b, pdMS_TO_TICKS(20)) && b.pressed) {
            if (b.id == BTN_BOOT) {
                int one = 1;
                xQueueSend(s_audio_cmd, &one, 0);
            } else {
                volume += (b.id == BTN_UP) ? VOLUME_STEP : -VOLUME_STEP;
                volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
                audio_set_volume(volume);
                show_volume(volume);
                ESP_LOGI(TAG, "Lautstärke %d", volume);
            }
        }
        ui_event_t ev;
        while (xQueueReceive(s_ui_events, &ev, 0)) {
            if (ev.kind == UI_STATE) {
                uint16_t color = strcmp(ev.state, "BEREIT") == 0 ? COLOR_GREEN : COLOR_YELLOW;
                show_line(40, ev.state, color, 3);
            } else if (ev.kind == UI_LEVELS) {
                char line[40];
                snprintf(line, sizeof(line), "MIC L: %.0f DB  %.0f%%", ev.levels.rms_db[0], ev.levels.peak[0]);
                show_line(130, line, COLOR_WHITE, S);
                snprintf(line, sizeof(line), "MIC R: %.0f DB  %.0f%%", ev.levels.rms_db[1], ev.levels.peak[1]);
                show_line(152, line, COLOR_WHITE, S);
            }
        }
    }
}
