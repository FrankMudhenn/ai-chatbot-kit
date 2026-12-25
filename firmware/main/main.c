// Etappe 4: Gespräch.
// BOOT halten und sprechen, loslassen: Der Server erkennt die Frage, fragt Claude
// und schickt die gesprochene Antwort zurück. BOOT während der Antwort unterbricht sie.
// UP/DOWN: Lautstärke.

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

static const char *TAG = "assistent";

#define CHUNK_FRAMES     320                            // 20 ms
#define MAX_REC_SECONDS  30
#define MIN_REC_FRAMES   (AUDIO_SAMPLE_RATE * 3 / 10)   // kürzer als 0,3 s: versehentlich gedrückt
#define RX_BUF_BYTES     (256 * 1024)                   // 8 s Ton vom Server
#define PREROLL_BYTES    (AUDIO_SAMPLE_RATE / 10 * 2)   // 100 ms vorpuffern
#define WAIT_TIMEOUT_MS  30000                          // so lange höchstens auf eine Antwort warten
#define VOLUME_START     70
#define VOLUME_STEP      10
#define PING_MS          5000

#define S 2
#define LINE_CHARS 26                                   // Zeichen je Zeile bei Schriftgröße 2

typedef enum { ST_IDLE, ST_RECORDING, ST_WAITING, ST_PLAYING } state_t;

static volatile state_t s_state = ST_IDLE;
static volatile bool s_stop_requested;      // BOOT losgelassen
static volatile int s_rec_frames;
static volatile bool s_server_done;         // audio_end vom Server erhalten
static StreamBufferHandle_t s_rx_audio;
static QueueHandle_t s_ui_q;                // Zustandswechsel für die Anzeige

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
        if (s_stop_requested || s_rec_frames >= AUDIO_SAMPLE_RATE * MAX_REC_SECONDS) {
            if (s_rec_frames < MIN_REC_FRAMES) {
                ESP_LOGI(TAG, "Zu kurz gedrückt, verworfen");
                net_send_json("{\"type\":\"audio_cancel\"}");
                set_state(ST_IDLE);
                continue;
            }
            ESP_LOGI(TAG, "Aufnahme fertig (%.1f s), warte auf Antwort", (float)s_rec_frames / AUDIO_SAMPLE_RATE);
            xStreamBufferReset(s_rx_audio);
            s_server_done = false;
            net_send_json("{\"type\":\"audio_end\"}");
            set_state(ST_WAITING);
            continue;
        }
        for (int i = 0; i < CHUNK_FRAMES; i++) {
            mono[i] = stereo[2 * i];   // Mikrofon L, R ist praktisch gleich (Etappe 2)
        }
        net_send_audio(mono, CHUNK_FRAMES);
        s_rec_frames += CHUNK_FRAMES;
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
            size_t avail = xStreamBufferBytesAvailable(s_rx_audio);
            if (avail >= PREROLL_BYTES || (s_server_done && avail > 0)) {
                carry = 0;
                set_state(ST_PLAYING);
            } else if (s_server_done) {
                ESP_LOGW(TAG, "Server hat keinen Ton geschickt");
                set_state(ST_IDLE);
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
        if (s_state != ST_PLAYING) {   // während des Wartens unterbrochen
            carry = 0;
            continue;
        }
        if (n < 2) {
            carry = (int)n;
            if (s_server_done && xStreamBufferIsEmpty(s_rx_audio)) {
                ESP_LOGI(TAG, "Antwort fertig");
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
    static const char *names[] = {"BEREIT", "HOERE ZU", "DENKE...", "SPRICHT"};
    static const uint16_t colors[] = {COLOR_GREEN, COLOR_RED, COLOR_YELLOW, COLOR_WHITE};
    show_line(28, names[st], colors[st], 3);
}

// UTF-8 auf die Zeichen der eigenen Schrift abbilden (ä -> AE usw.).
static void fold_ascii(const char *in, char *out, size_t size)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 3 < size; p++) {
        if (*p < 0x80) {
            out[o++] = (char)*p;
            continue;
        }
        const char *rep = "?";
        if (p[0] == 0xC3 && p[1]) {
            switch (p[1]) {
            case 0xA4: case 0x84: rep = "AE"; break;
            case 0xB6: case 0x96: rep = "OE"; break;
            case 0xBC: case 0x9C: rep = "UE"; break;
            case 0x9F: rep = "SS"; break;
            default: break;
            }
            p++;
        } else {
            while ((p[1] & 0xC0) == 0x80) {   // restliche Bytes des Zeichens überspringen
                p++;
            }
        }
        for (; *rep && o + 1 < size; rep++) {
            out[o++] = *rep;
        }
    }
    out[o] = '\0';
}

// Erkannte Frage auf bis zu 3 Zeilen umbrechen
static void show_transcript(const char *utf8)
{
    char text[NET_TEXT_MAX * 2];
    fold_ascii(utf8, text, sizeof(text));
    const char *p = text;
    for (int line = 0; line < 3; line++) {
        char buf[LINE_CHARS + 1] = "";
        while (*p == ' ') {
            p++;
        }
        size_t len = strlen(p);
        size_t take = len > LINE_CHARS ? LINE_CHARS : len;
        if (len > LINE_CHARS) {
            size_t cut = take;
            while (cut > 0 && p[cut] != ' ') {
                cut--;
            }
            if (cut > 0) {
                take = cut;
            }
        }
        memcpy(buf, p, take);
        buf[take] = '\0';
        p += take;
        show_line(64 + line * 22, buf, COLOR_WHITE, S);
    }
}

static void show_status(int ping_ms, int volume)
{
    char line[48];
    if (!wifi_is_connected()) {
        snprintf(line, sizeof(line), "WLAN: SUCHE...");
    } else if (!net_is_connected()) {
        snprintf(line, sizeof(line), "WLAN %d  SERVER: AUS", wifi_rssi());
    } else {
        snprintf(line, sizeof(line), "WLAN %d  PING %d MS", wifi_rssi(), ping_ms);
    }
    show_line(152, line, net_is_connected() ? COLOR_GRAY : COLOR_RED, S);
    snprintf(line, sizeof(line), "LAUTSTAERKE: %d", volume);
    show_line(174, line, COLOR_GRAY, S);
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

static void start_recording(void)
{
    if (s_state == ST_WAITING || s_state == ST_PLAYING) {
        ESP_LOGI(TAG, "Antwort unterbrochen");
    }
    xStreamBufferReset(s_rx_audio);
    s_stop_requested = false;
    s_rec_frames = 0;
    net_send_json("{\"type\":\"audio_start\"}");   // beendet auf dem Server auch eine laufende Antwort
    set_state(ST_RECORDING);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Etappe 4: Gespräch");
    ESP_ERROR_CHECK(display_init());
    display_text(4, 4, "SPRACHASSISTENT", COLOR_WHITE, COLOR_BLACK, S);
    show_line(28, "START...", COLOR_YELLOW, 3);

    if (audio_init(i2c_init()) != ESP_OK) {
        show_line(28, "AUDIOFEHLER", COLOR_RED, 3);
        return;
    }
    int volume = VOLUME_START;
    audio_set_volume(volume);

    s_ui_q = xQueueCreate(8, sizeof(state_t));
    s_rx_audio = xStreamBufferCreateWithCaps(RX_BUF_BYTES, 1, MALLOC_CAP_SPIRAM);
    QueueHandle_t net_q = xQueueCreate(8, sizeof(net_event_t));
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
    show_line(222, "BOOT HALTEN = SPRECHEN", COLOR_GRAY, S);

    int ping_ms = -1;
    int64_t next_ping = 0, next_status = 0, wait_since = 0;
    while (true) {
        int64_t now = esp_timer_get_time() / 1000;
        if (!net_started && wifi_is_connected()) {
            ESP_ERROR_CHECK(net_start(net_q, s_rx_audio));
            net_started = true;
        }

        button_event_t b;
        if (xQueueReceive(btn_q, &b, pdMS_TO_TICKS(20))) {
            if (b.id == BTN_BOOT && b.pressed) {
                if (!net_is_connected()) {
                    ESP_LOGW(TAG, "Kein Server, BOOT ignoriert");
                } else if (s_state != ST_RECORDING) {
                    start_recording();
                }
            } else if (b.id == BTN_BOOT && !b.pressed) {
                if (s_state == ST_RECORDING) {
                    s_stop_requested = true;
                }
            } else if (b.pressed) {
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
                if (s_state == ST_RECORDING) {
                    set_state(ST_IDLE);
                }
                s_server_done = true;   // nicht ewig auf eine Antwort warten
                break;
            case NET_EV_AUDIO_END:
                s_server_done = true;
                break;
            case NET_EV_PONG:
                ping_ms = ev.value;
                break;
            case NET_EV_TRANSCRIPT:
                show_transcript(ev.text);
                break;
            case NET_EV_SPEAKING:
                break;
            }
            next_status = 0;
        }

        state_t st;
        while (xQueueReceive(s_ui_q, &st, 0)) {
            show_state(st);
            if (st == ST_RECORDING) {
                show_transcript("");
            }
            wait_since = (st == ST_WAITING) ? now : 0;
        }
        if (wait_since && s_state == ST_WAITING && now - wait_since > WAIT_TIMEOUT_MS) {
            ESP_LOGW(TAG, "Keine Antwort vom Server");
            show_transcript("KEINE ANTWORT VOM SERVER");
            set_state(ST_IDLE);
            wait_since = 0;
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
