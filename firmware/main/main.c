// Sprachassistent (Etappe 5: Anzeige).
// BOOT halten und sprechen, loslassen: Der Server erkennt die Frage, fragt Claude
// und schickt die gesprochene Antwort zurück. BOOT während der Antwort unterbricht sie.
// "Computer" sagen oder UP/DOWN halten: sprechen (BOOT geht auch). UP/DOWN kurz tippen: Lautstärke.
// Der Bildschirm zeigt Zustand, Pegel, Frage und Antwort (ui.c).

#include <math.h>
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
#include "nvs.h"
#include "ui.h"
#include "touch.h"
#include "wake.h"
#include "config.h"
#include "setup.h"
#include "ota.h"
#include "esp_app_desc.h"
#include "esp_system.h"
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

#define LIMIT_LEVEL      0.5f                           // Spitzen auf -6 dBFS begrenzen (Strom, Display-Flimmern)
#define LIMIT_RELEASE    0.00125f                       // Rückkehr der Verstärkung, etwa 50 ms
#define HOLD_MS          300
#define SETUP_HOLD_MS    3000                           // UP und DOWN zusammen halten: Einrichtung                            // ab so langem Halten beginnt die Aufnahme
#define PREROLL_CHUNKS   20                             // 400 ms Ton vor dem Aufnahmebeginn mitschicken
#define ERROR_SHOW_MS    5000                           // so lange bleibt eine vorübergehende Fehlermeldung stehen

typedef enum { ST_IDLE, ST_RECORDING, ST_WAITING, ST_PLAYING } state_t;

static volatile state_t s_state = ST_IDLE;
static volatile bool s_stop_requested;      // BOOT losgelassen
static volatile int s_rec_frames;
static volatile bool s_server_done;         // audio_end vom Server erhalten
static StreamBufferHandle_t s_rx_audio;
static QueueHandle_t s_ui_q;                // Zustandswechsel für die Anzeige
static volatile bool s_cancel_requested;    // Aufnahme verwerfen (nach dem Aktivierungswort nichts gesagt)
static volatile bool s_beep_requested;      // kurzer Ton als Zeichen "ich höre"
static volatile bool s_send_preroll;        // beim nächsten Aufnahmeblock zuerst den Vorlauf senden
static volatile int s_mic_level;            // 0..100, für die Anzeige
static volatile int s_out_level;

// Pegel eines Blocks als 0..100, linear in dB zwischen floor_db und top_db
static int level_of(const int16_t *x, int n, int step, float floor_db, float top_db)
{
    int64_t sum = 0;
    for (int i = 0; i < n; i += step) {
        sum += (int32_t)x[i] * x[i];
    }
    float rms = sqrtf((float)sum / (n / step)) / 32768.0f;
    float db = 20.0f * log10f(rms + 1e-6f);
    int v = (int)((db - floor_db) * 100.0f / (top_db - floor_db));
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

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
    static int16_t ring[PREROLL_CHUNKS][CHUNK_FRAMES];   // die letzten 400 ms vor der Aufnahme
    int ring_pos = 0;
    while (true) {
        audio_read(stereo, CHUNK_FRAMES);
        wake_feed(stereo, CHUNK_FRAMES);
        if (s_state != ST_RECORDING) {
            for (int i = 0; i < CHUNK_FRAMES; i++) {
                ring[ring_pos][i] = stereo[2 * i];
            }
            ring_pos = (ring_pos + 1) % PREROLL_CHUNKS;
            continue;
        }
        if (s_send_preroll) {
            s_send_preroll = false;
            for (int k = 0; k < PREROLL_CHUNKS; k++) {
                net_send_audio(ring[(ring_pos + k) % PREROLL_CHUNKS], CHUNK_FRAMES);
            }
            s_rec_frames += PREROLL_CHUNKS * CHUNK_FRAMES;
        }
        if (s_cancel_requested) {
            s_cancel_requested = false;
            ESP_LOGI(TAG, "Nichts gesagt, verworfen");
            net_send_json("{\"type\":\"audio_cancel\"}");
            set_state(ST_IDLE);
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
            mono[i] = stereo[2 * i];   // Kanal 0: Mikrofon (Kanal 1 ist die Lautsprecher-Referenz)
        }
        net_send_audio(mono, CHUNK_FRAMES);
        s_rec_frames += CHUNK_FRAMES;
        s_mic_level = level_of(mono, CHUNK_FRAMES, 1, -55.0f, -20.0f);
    }
}

// ---------- Wiedergabe: spielt, was der Server schickt ----------

static void playback_task(void *arg)
{
    static uint8_t buf[CHUNK_FRAMES * 2 + 1];
    static int16_t stereo[CHUNK_FRAMES * 2];
    int carry = 0;   // ungerades Byte aus dem letzten Block
    float gain = 1.0f;   // Verstärkung des Begrenzers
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
        if (s_beep_requested) {
            s_beep_requested = false;
            // 120 ms, 1 kHz, leise, mit weichem Ein- und Ausblenden
            for (int blk = 0; blk < 6; blk++) {
                for (int i = 0; i < CHUNK_FRAMES; i++) {
                    int n = blk * CHUNK_FRAMES + i;
                    float env = n < 320 ? n / 320.0f : (n > 1600 ? (1920 - n) / 320.0f : 1.0f);
                    int16_t v = (int16_t)(6000.0f * env * sinf(2.0f * 3.14159265f * 1000.0f * n / AUDIO_SAMPLE_RATE));
                    stereo[2 * i] = v;
                    stereo[2 * i + 1] = v;
                }
                audio_write(stereo, CHUNK_FRAMES);
            }
            continue;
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
            // Begrenzer: sofort leiser bei einer Spitze, langsam wieder zurück
            float x = v / 32768.0f;
            float a = x < 0 ? -x : x;
            float target = (a * gain > LIMIT_LEVEL) ? LIMIT_LEVEL / a : 1.0f;
            if (target < gain) {
                gain = target;
            } else {
                gain += (1.0f - gain) * LIMIT_RELEASE;
            }
            int16_t y = (int16_t)(x * gain * 32767.0f);
            stereo[2 * i] = y;
            stereo[2 * i + 1] = y;
        }
        carry = n & 1;
        if (carry) {
            buf[0] = buf[n - 1];
        }
        s_out_level = level_of(stereo, samples * 2, 2, -45.0f, -10.0f);
        audio_write(stereo, samples);
    }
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

static void start_recording(bool preroll)
{
    if (s_state == ST_WAITING || s_state == ST_PLAYING) {
        ESP_LOGI(TAG, "Antwort unterbrochen");
    }
    xStreamBufferReset(s_rx_audio);
    s_stop_requested = false;
    s_rec_frames = 0;
    s_cancel_requested = false;
    // preroll = Taste (Vorlauf mitschicken), sonst Aktivierungswort;
    // nach dem Aktivierungswort schweigt der Server bei leerer Erkennung
    net_send_json(preroll ? "{\"type\":\"audio_start\",\"source\":\"button\"}"
                          : "{\"type\":\"audio_start\",\"source\":\"wake\"}");
    s_send_preroll = preroll;   // beendet auf dem Server auch eine laufende Antwort
    set_state(ST_RECORDING);
}

// Lautstärke im NVS, damit sie einen Neustart übersteht
static int volume_load(void)
{
    nvs_handle_t h;
    int32_t v = VOLUME_START;
    if (nvs_open("assistent", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i32(h, "volume", &v);
        nvs_close(h);
    }
    return v < 0 ? 0 : (v > 100 ? 100 : (int)v);
}

static void volume_save(int v)
{
    nvs_handle_t h;
    if (nvs_open("assistent", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "volume", v);
        nvs_commit(h);
        nvs_close(h);
    }
}

// Was die Anzeige gerade zeigen soll: Verbindungsfehler gehen vor, im Ruhezustand
// auch eine vorübergehende Fehlermeldung, sonst der Zustand des Ablaufs.
static ui_mode_t desired_mode(state_t st, const char **detail, const char *err, int64_t err_until, int64_t now)
{
    static bool ever_online;     // vor der ersten Verbindung ist "nicht verbunden" kein Fehler
    *detail = NULL;
    if (wifi_is_connected() && net_is_connected()) {
        ever_online = true;
    }
    if (!wifi_is_connected()) {
        *detail = ever_online ? "KEIN WLAN" : "VERBINDE WLAN";
        return ever_online ? UI_ERROR : UI_THINKING;
    }
    if (!net_is_connected()) {
        *detail = ever_online ? "SERVER WEG" : "VERBINDE SERVER";
        return ever_online ? UI_ERROR : UI_THINKING;
    }
    switch (st) {
    case ST_RECORDING: return UI_LISTENING;
    case ST_WAITING:   return UI_THINKING;
    case ST_PLAYING:   return UI_SPEAKING;
    case ST_IDLE:
    default:
        if (now < err_until) {
            *detail = err;
            return UI_ERROR;
        }
        return UI_READY;
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Sprachassistent, Firmware %s", esp_app_get_description()->version);
    ESP_ERROR_CHECK(display_init());
    ESP_ERROR_CHECK(config_init());
    if (config_setup_requested() || !config_complete()) {
        setup_run();   // kehrt nicht zurück
    }
    ui_init();

    i2c_master_bus_handle_t i2c_bus = i2c_init();
    if (audio_init(i2c_bus) != ESP_OK) {
        // Nicht stehen bleiben: Der Fehler war bisher vorübergehend, ein Neustart hilft meist
        ui_set_mode(UI_ERROR, "AUDIO");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    if (BOARD_HAS_TOUCH && touch_init(i2c_bus) != ESP_OK) {
        ESP_LOGW(TAG, "Touch nicht verfügbar");
    }
    if (wake_init() != ESP_OK) {
        ESP_LOGW(TAG, "Aktivierungswort nicht verfügbar, nur Tasten");
    }
    int volume = VOLUME_START;

    s_ui_q = xQueueCreate(8, sizeof(state_t));
    s_rx_audio = xStreamBufferCreateWithCaps(RX_BUF_BYTES, 1, MALLOC_CAP_SPIRAM);
    QueueHandle_t net_q = xQueueCreate(16, sizeof(net_event_t));
    QueueHandle_t btn_q = xQueueCreate(8, sizeof(button_event_t));
    if (!s_ui_q || !s_rx_audio || !net_q || !btn_q) {
        ui_set_mode(UI_ERROR, "KEIN SPEICHER");
        return;
    }

    ESP_ERROR_CHECK(wifi_start());
    volume = volume_load();
    audio_set_volume(volume);
    int saved_volume = volume;
    int64_t save_at = 0;              // Lautstärke erst speichern, wenn sie eine Weile gleich bleibt
    bool net_started = false;   // WebSocket erst nach der ersten IP-Adresse starten

    // Audio-Tasks mit höherer Priorität als Netz und Anzeige
    xTaskCreate(mic_task, "mic", 4096, NULL, 7, NULL);
    xTaskCreate(playback_task, "play", 4096, NULL, 7, NULL);
    buttons_start(btn_q);

    static net_event_t ev;            // static: zu groß für den Stack der Hauptschleife
    static char err_text[24] = "";
    int64_t err_until = 0;
    ui_mode_t shown = (ui_mode_t)-1;
    const char *shown_detail = NULL;
    int ping_ms = -1;
    int64_t next_ping = 0, next_status = 0, wait_since = 0;
    int held_btn = -1;                // gedrückte Taste, -1 = keine
    bool down[BTN_COUNT] = {false};
    int64_t both_since = 0;           // seit wann UP und DOWN zusammen gedrückt sind
    bool wake_rec = false;            // Aufnahme wurde per Aktivierungswort gestartet
    bool ota_pending = false;         // Server bietet neue Firmware an
    int ota_shown = -2;
    int64_t held_since = 0, rec_started_at = -1;

    while (true) {
        int64_t now = esp_timer_get_time() / 1000;
        if (!net_started && wifi_is_connected()) {
            ESP_ERROR_CHECK(net_start(net_q, s_rx_audio));
            net_started = true;
        }

        button_event_t b;
        if (xQueueReceive(btn_q, &b, pdMS_TO_TICKS(20))) {
            down[b.id] = b.pressed;
            if (down[BTN_UP] && down[BTN_DOWN]) {
                if (!both_since) {
                    both_since = now;
                    if (s_state == ST_RECORDING) {
                        s_cancel_requested = true;   // war keine Frage
                    }
                }
            } else {
                both_since = 0;
            }
            if (b.pressed) {
                if (held_btn < 0) {
                    held_btn = b.id;
                    held_since = now;
                }
            } else if ((int)b.id == held_btn) {
                if (s_state == ST_RECORDING) {
                    s_stop_requested = true;              // losgelassen: Frage abschicken
                } else if (now - held_since < HOLD_MS && b.id != BTN_BOOT) {
                    volume += (b.id == BTN_UP) ? VOLUME_STEP : -VOLUME_STEP;   // kurz getippt
                    volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
                    audio_set_volume(volume);
                    save_at = now + 3000;
                    next_status = 0;
                }
                held_btn = -1;
            }
        }
        if (both_since) {
            held_btn = -1;                            // keine Aufnahme und keine Lautstärke
            if (now - both_since >= SETUP_HOLD_MS) {
                ESP_LOGI(TAG, "Einrichtung angefordert");
                ui_set_mode(UI_THINKING, "EINRICHTUNG");
                config_request_setup();
                vTaskDelay(pdMS_TO_TICKS(300));
                esp_restart();
            }
        }
        // Lange genug gehalten: Aufnahme beginnen (unterbricht auch eine laufende Antwort)
        // (rec_started_at: je Tastendruck nur eine Aufnahme, auch wenn die nach 30 s endet)
        if (held_btn >= 0 && s_state != ST_RECORDING && rec_started_at != held_since
            && now - held_since >= HOLD_MS) {
            if (!net_is_connected()) {
                ESP_LOGW(TAG, "Kein Server, Taste ignoriert");
                held_btn = -1;
            } else {
                err_until = 0;
                ui_clear_text();
                start_recording(true);
                rec_started_at = held_since;
                wake_rec = false;
            }
        }

        // Aktivierungswort oder zweimal Tippen: auch während er denkt oder spricht, dann
        // unterbricht es. Danach endet die Aufnahme nach einer Pause, wie beim Wort.
        bool tapped = touch_take_double_tap();
        if (wake_take_detected() || tapped) {
            if (s_state != ST_RECORDING && net_is_connected()) {
                err_until = 0;
                ui_clear_text();
                start_recording(false);       // das Wort selbst nicht mitschicken
                wake_rec = true;
                wake_listen_start(now);
                s_beep_requested = true;
            } else {
                ESP_LOGI(TAG, "Aktivierungswort ignoriert (Zustand %d)", s_state);
            }
        }
        if (wake_rec) {
            if (s_state != ST_RECORDING) {
                wake_rec = false;
            } else if (!s_stop_requested) {
                int r = wake_listen_poll(now);
                if (r == 1) {
                    s_stop_requested = true;  // Pause nach dem Sprechen: abschicken
                } else if (r == 2) {
                    s_cancel_requested = true;
                }
            }
        }

        while (xQueueReceive(net_q, &ev, 0)) {
            switch (ev.kind) {
            case NET_EV_CONNECTED:
                next_ping = 0;
                ota_mark_valid();             // neue Firmware hat den Server erreicht
                break;
            case NET_EV_OTA:
                ota_pending = true;           // ausführen, sobald das Gerät nichts zu tun hat
                ESP_LOGI(TAG, "Update auf %s angeboten", ev.text);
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
                ui_add_question(ev.text);
                break;
            case NET_EV_REPLY:
                ui_append_answer(ev.text);
                break;
            case NET_EV_ERROR:
                ESP_LOGW(TAG, "Server meldet Fehler: %s", ev.text);
                strlcpy(err_text, ev.text[0] ? ev.text : "SERVERFEHLER", sizeof(err_text));
                err_until = now + ERROR_SHOW_MS;
                break;
            case NET_EV_SPEAKING:
                break;
            }
            next_status = 0;
        }

        state_t st;
        while (xQueueReceive(s_ui_q, &st, 0)) {
            wait_since = (st == ST_WAITING) ? now : 0;
        }
        if (wait_since && s_state == ST_WAITING && now - wait_since > WAIT_TIMEOUT_MS) {
            ESP_LOGW(TAG, "Keine Antwort vom Server");
            strlcpy(err_text, "KEINE ANTWORT", sizeof(err_text));
            err_until = now + ERROR_SHOW_MS;
            set_state(ST_IDLE);
            wait_since = 0;
        }

        if (save_at && now >= save_at) {
            save_at = 0;
            if (volume != saved_volume) {
                volume_save(volume);
                saved_volume = volume;
            }
        }

        if (ota_pending && s_state == ST_IDLE && !ota_running()) {
            ota_pending = false;
            ota_start();
        }
        if (ota_running()) {
            int p = ota_progress();
            if (p / 10 != ota_shown / 10) {
                char d[24];
                snprintf(d, sizeof(d), "UPDATE %d%%", p < 0 ? 0 : p);
                ui_set_mode(UI_THINKING, d);
                ota_shown = p;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;                         // während des Updates nichts anderes
        }
        if (ota_failed()) {
            ota_shown = -2;
            err_until = now + ERROR_SHOW_MS;
            strlcpy(err_text, "UPDATE FEHLGESCHLAGEN", sizeof(err_text));
            shown = (ui_mode_t)-1;
        }

        // Anzeige nachführen
        const char *detail;
        ui_mode_t mode = desired_mode(s_state, &detail, err_text, err_until, now);
        if (mode != shown || detail != shown_detail) {
            ui_set_mode(mode, detail);
            shown = mode;
            shown_detail = detail;
        }
        ui_set_level(mode == UI_LISTENING ? s_mic_level : s_out_level);
        ui_tick();

        if (net_is_connected() && now >= next_ping && s_state == ST_IDLE) {
            net_send_ping();
            next_ping = now + PING_MS;
        }
        if (now >= next_status) {
            ui_set_status(wifi_is_connected(), wifi_rssi(), net_is_connected(), ping_ms, volume);
            next_status = now + 1000;
        }
    }
}
