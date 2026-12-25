// Etappe 3: Netz.
// WLAN mit Wiederverbinden, WebSocket zum Server, Ton hin und zurück.
// BOOT: 3 s aufnehmen und zum Server streamen, der Server schickt den Ton zurück,
// das Gerät spielt ihn ab. UP/DOWN: Lautstärke.

#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "board.h"
#include "buttons.h"
#include "display.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "net.h"
#include "wifi.h"

static const char *TAG = "etappe3";

#define CHUNK_FRAMES   320                     // 20 ms
#define REC_SECONDS    3
#define RX_BUF_BYTES   (256 * 1024)            // 8 s Ton vom Server
#define PREROLL_BYTES  (AUDIO_SAMPLE_RATE / 10 * 2)   // 100 ms vorpuffern
#define VOLUME_START   70
#define VOLUME_STEP    10
#define PING_MS        5000

#define S 2

typedef enum { ST_IDLE, ST_RECORDING, ST_WAITING, ST_PLAYING } state_t;

static volatile state_t s_state = ST_IDLE;
static volatile int s_rec_frames_left;
static volatile bool s_server_done;            // audio_end vom Server erhalten
static StreamBufferHandle_t s_rx_audio;
static QueueHandle_t s_ui_q;                   // Zustandswechsel für die Anzeige

static void set_state(state_t st)
{
    s_state = st;
    xQueueSend(s_ui_q, (const void *)&st, 0);
}

// ---------- Aufnahme: liest dauernd, streamt nur während ST_RECORDING ----------

static void mic_task(void *arg)
{
    static int16_t stereo[CHUNK_FRAMES * 2];
    static int16_t mono[CHUNK_FRAMES];
    while (true) {
        audio_read(stereo, CHUNK_FRAMES);
        if (s_state != ST_RECORDING) {
            continue;
        }
        for (int i = 0; i < CHUNK_FRAMES; i++) {
            mono[i] = stereo[2 * i];   // Mikrofon L, R ist praktisch gleich (Etappe 2)
        }
        net_send_audio(mono, CHUNK_FRAMES);
        s_rec_frames_left -= CHUNK_FRAMES;
        if (s_rec_frames_left <= 0) {
            net_send_json("{\"type\":\"audio_end\"}");
            ESP_LOGI(TAG, "Aufnahme fertig, warte auf Antwort");
            s_server_done = false;
            set_state(ST_WAITING);
        }
    }
}

// ---------- Wiedergabe: spielt, was der Server schickt ----------

static void playback_task(void *arg)
{
    static uint8_t buf[CHUNK_FRAMES * 2 + 1];
    static int16_t stereo[CHUNK_FRAMES * 2];
    int carry = 0;   // ungerades Byte aus dem letzten Block
    while (true) {
        if (s_state == ST_WAITING) {
            // vorpuffern, damit kleine Netzaussetzer nicht hörbar werden
            if (xStreamBufferBytesAvailable(s_rx_audio) >= PREROLL_BYTES || s_server_done) {
                if (xStreamBufferBytesAvailable(s_rx_audio) > 0) {
                    set_state(ST_PLAYING);
                } else {
                    ESP_LOGW(TAG, "Server hat keinen Ton geschickt");
                    set_state(ST_IDLE);
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
        }
        if (s_state != ST_PLAYING) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        size_t n = xStreamBufferReceive(s_rx_audio, buf + carry, CHUNK_FRAMES * 2, pdMS_TO_TICKS(50));
        n += carry;
        if (n < 2) {
            carry = (int)n;
            if (s_server_done && xStreamBufferIsEmpty(s_rx_audio)) {
                ESP_LOGI(TAG, "Wiedergabe fertig");
                carry = 0;
                set_state(ST_IDLE);
            }
            continue;
        }
        int samples = n / 2;
        for (int i = 0; i < samples; i++) {
            int16_t v;
            memcpy(&v, buf + 2 * i, 2);
            stereo[2 * i] = v;
            stereo[2 * i + 1] = v;
        }
        carry = n & 1;
        if (carry) {
            buf[0] = buf[n - 1];
        }
        audio_write(stereo, samples);
    }
}

// ---------- Anzeige ----------

static void show_line(int y, const char *text, uint16_t color, int scale)
{
    display_fill_rect(0, y, display_width(), 7 * scale, COLOR_BLACK);
    display_text(4, y, text, color, COLOR_BLACK, scale);
}

static void show_state(state_t st)
{
    static const char *names[] = {"BEREIT", "AUFNAHME", "WARTE...", "WIEDERGABE"};
    show_line(28, names[st], st == ST_IDLE ? COLOR_GREEN : COLOR_YELLOW, 3);
}

static void show_status(int ping_ms, int volume)
{
    char line[48];
    if (wifi_is_connected()) {
        snprintf(line, sizeof(line), "WLAN: OK %d DBM", wifi_rssi());
        show_line(64, line, COLOR_GREEN, S);
        snprintf(line, sizeof(line), "IP: %s", wifi_ip());
        show_line(86, line, COLOR_WHITE, S);
    } else {
        show_line(64, "WLAN: SUCHE...", COLOR_RED, S);
        show_line(86, "", COLOR_WHITE, S);
    }
    show_line(108, net_is_connected() ? "SERVER: OK" : "SERVER: GETRENNT",
              net_is_connected() ? COLOR_GREEN : COLOR_RED, S);
    if (ping_ms >= 0) {
        snprintf(line, sizeof(line), "PING: %d MS", ping_ms);
    } else {
        snprintf(line, sizeof(line), "PING: -");
    }
    show_line(130, line, COLOR_WHITE, S);
    net_stats_t st = net_stats();
    snprintf(line, sizeof(line), "TX: %lu B  -%lu", (unsigned long)st.tx_bytes, (unsigned long)st.tx_dropped);
    show_line(152, line, COLOR_GRAY, S);
    snprintf(line, sizeof(line), "RX: %lu B  -%lu", (unsigned long)st.rx_bytes, (unsigned long)st.rx_dropped);
    show_line(174, line, COLOR_GRAY, S);
    snprintf(line, sizeof(line), "LAUTSTAERKE: %d", volume);
    show_line(196, line, COLOR_WHITE, S);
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
    return bus;
}

void app_main(void)
{
    ESP_LOGI(TAG, "Etappe 3: Netz");
    ESP_ERROR_CHECK(display_init());
    display_text(4, 4, "ETAPPE 3: NETZ", COLOR_WHITE, COLOR_BLACK, S);
    show_line(28, "START...", COLOR_YELLOW, 3);

    if (audio_init(i2c_init()) != ESP_OK) {
        show_line(28, "AUDIOFEHLER", COLOR_RED, 3);
        return;
    }
    int volume = VOLUME_START;
    audio_set_volume(volume);

    s_ui_q = xQueueCreate(8, sizeof(state_t));
    s_rx_audio = xStreamBufferCreateWithCaps(RX_BUF_BYTES, 1, MALLOC_CAP_SPIRAM);
    QueueHandle_t net_q = xQueueCreate(16, sizeof(net_event_t));
    QueueHandle_t btn_q = xQueueCreate(8, sizeof(button_event_t));
    if (!s_ui_q || !s_rx_audio || !net_q || !btn_q) {
        show_line(28, "KEIN SPEICHER", COLOR_RED, 3);
        return;
    }

    ESP_ERROR_CHECK(wifi_start());
    bool net_started = false;   // WebSocket erst nach der ersten IP-Adresse starten

    // Audio-Tasks mit höherer Priorität als Netz und Anzeige
    xTaskCreate(mic_task, "mic", 4096, NULL, 7, NULL);
    xTaskCreate(playback_task, "play", 4096, NULL, 7, NULL);
    buttons_start(btn_q);

    show_state(ST_IDLE);
    show_line(222, "BOOT=AUFNAHME 3S", COLOR_GRAY, S);

    int ping_ms = -1;
    int64_t next_ping = 0, next_status = 0;
    while (true) {
        int64_t now = esp_timer_get_time() / 1000;
        if (!net_started && wifi_is_connected()) {
            ESP_ERROR_CHECK(net_start(net_q, s_rx_audio));
            net_started = true;
        }

        button_event_t b;
        if (xQueueReceive(btn_q, &b, pdMS_TO_TICKS(20)) && b.pressed) {
            if (b.id == BTN_BOOT) {
                if (s_state != ST_IDLE) {
                    ESP_LOGI(TAG, "Beschäftigt, BOOT ignoriert");
                } else if (!net_is_connected()) {
                    ESP_LOGW(TAG, "Kein Server, BOOT ignoriert");
                } else {
                    net_reset_stats();
                    xStreamBufferReset(s_rx_audio);
                    net_send_json("{\"type\":\"audio_start\"}");
                    s_rec_frames_left = AUDIO_SAMPLE_RATE * REC_SECONDS;
                    ESP_LOGI(TAG, "Aufnahme %d s", REC_SECONDS);
                    set_state(ST_RECORDING);
                }
            } else {
                volume += (b.id == BTN_UP) ? VOLUME_STEP : -VOLUME_STEP;
                volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
                audio_set_volume(volume);
                next_status = 0;
            }
        }

        net_event_t ev;
        while (xQueueReceive(net_q, &ev, 0)) {
            switch (ev.kind) {
            case NET_EV_CONNECTED:
                next_ping = 0;
                break;
            case NET_EV_DISCONNECTED:
                ping_ms = -1;
                if (s_state == ST_RECORDING || s_state == ST_WAITING) {
                    s_server_done = true;   // nicht ewig warten
                }
                break;
            case NET_EV_AUDIO_END:
                s_server_done = true;
                break;
            case NET_EV_PONG:
                ping_ms = ev.value;
                break;
            }
            next_status = 0;
        }

        state_t st;
        while (xQueueReceive(s_ui_q, &st, 0)) {
            show_state(st);
            next_status = 0;
        }

        if (net_is_connected() && now >= next_ping && s_state == ST_IDLE) {
            net_send_ping();
            next_ping = now + PING_MS;
        }
        if (now >= next_status) {
            show_status(ping_ms, volume);
            next_status = now + 1000;
        }
    }
}
