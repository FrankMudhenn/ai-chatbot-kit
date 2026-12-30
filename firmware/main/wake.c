#include "wake.h"
#include <string.h>
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "model_path.h"

static const char *TAG = "wake";

#define SILENCE_MS     500      // so lange Stille nach dem Sprechen beendet die Frage
#define NO_SPEECH_MS   4000     // so lange nach dem Aktivierungswort auf den Anfang warten
#define MIN_SPEECH_MS  400      // so viel Sprache insgesamt, bevor eine Pause die Frage beendet
#define MAX_LISTEN_MS  12000    // spätestens dann abschicken (z. B. wenn Musik die Pause überdeckt)
// Erkennungsschwelle (Computer: Modell 0,65, wir 0,55); kleiner = empfindlicher, öfter Fehlalarm
#define WAKE_THRESHOLD (CONFIG_WAKE_THRESHOLD_PCT / 100.0f)

static const esp_afe_sr_iface_t *s_afe;
static esp_afe_sr_data_t *s_data;
static int16_t *s_feed_buf;      // sammelt Blöcke bis zur Größe, die ESP-SR erwartet
static int s_feed_frames, s_feed_fill;
static volatile bool s_detected;
static volatile bool s_speech_seen;
static volatile int64_t s_last_speech_ms;
static volatile int64_t s_listen_start_ms;
static volatile int s_speech_ms;            // Sprache seit dem Aktivierungswort
static int s_fetch_ms;                      // Dauer eines Fetch-Blocks

static void fetch_task(void *arg)
{
    while (true) {
        afe_fetch_result_t *r = s_afe->fetch(s_data);
        if (!r || r->ret_value == ESP_FAIL) {
            continue;
        }
        if (r->wakeup_state == WAKENET_DETECTED) {
            ESP_LOGI(TAG, "Aktivierungswort erkannt");
            s_detected = true;
        }
        if (r->vad_state == VAD_SPEECH) {
            int64_t now = esp_timer_get_time() / 1000;
            if (now - s_listen_start_ms > 300) {   // Ausklang des Aktivierungsworts nicht mitzählen
                // Erst nach etwas Sprache zählt eine Pause als Ende der Frage. Sonst beendet
                // z. B. Musik, die gleich danach leiser gestellt wird, die Aufnahme sofort.
                s_speech_ms += s_fetch_ms;
                if (s_speech_ms >= MIN_SPEECH_MS) {
                    s_speech_seen = true;
                }
                s_last_speech_ms = now;
            }
        }
    }
}

esp_err_t wake_init(void)
{
    srmodel_list_t *models = esp_srmodel_init("model");
    if (!models) {
        ESP_LOGE(TAG, "Keine Modelle in der Partition 'model'");
        return ESP_FAIL;
    }
    char *wn = esp_srmodel_filter(models, ESP_WN_PREFIX, CONFIG_WAKE_WORD_MODEL);
    if (!wn) {
        ESP_LOGE(TAG, "Modell für '%s' fehlt", CONFIG_WAKE_WORD_MODEL);
        return ESP_FAIL;
    }
    // "MR": ein Mikrofon und die Lautsprecher-Referenz. Mit der Echounterdrückung (AEC)
    // hört er das Aktivierungswort auch, während er selbst spricht. Die beiden Mikrofonkanäle
    // liefern praktisch dasselbe Signal (Etappe 2), deshalb nur eines.
    afe_config_t *cfg = afe_config_init("MR", models, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    if (!cfg) {
        return ESP_FAIL;
    }
    cfg->wakenet_init = true;
    cfg->wakenet_model_name = wn;
    cfg->wakenet_mode = DET_MODE_95;   // "aggressive"; DET_MODE_90 ist laut Header nur für WakeNet10
    cfg->aec_init = true;
    cfg->ns_init = false;              // Geräuschunterdrückung kann die Erkennung verschlechtern
    cfg->vad_init = true;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg->afe_perferred_core = 1;
    afe_config_print(cfg);

    s_afe = esp_afe_handle_from_config(cfg);
    s_data = s_afe->create_from_config(cfg);
    afe_config_free(cfg);
    if (!s_data) {
        return ESP_FAIL;
    }
    s_feed_frames = s_afe->get_feed_chunksize(s_data);
    s_fetch_ms = s_afe->get_fetch_chunksize(s_data) * 1000 / 16000;
    int ch = s_afe->get_feed_channel_num(s_data);
    ESP_LOGI(TAG, "ESP-SR bereit (%s), Block %d Frames, %d Kanal, Schwelle %.2f", wn, s_feed_frames, ch, WAKE_THRESHOLD);
    if (ch != 2) {
        ESP_LOGE(TAG, "Unerwartete Kanalzahl %d", ch);
        return ESP_FAIL;
    }
    if (WAKE_THRESHOLD > 0 && s_afe->set_wakenet_threshold(s_data, 1, WAKE_THRESHOLD) != 1) {
        ESP_LOGW(TAG, "Schwelle nicht gesetzt");
    }
    s_feed_buf = heap_caps_malloc(s_feed_frames * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_feed_buf) {
        return ESP_ERR_NO_MEM;
    }
    xTaskCreatePinnedToCore(fetch_task, "wake", 8192, NULL, 5, NULL, 1);
    return ESP_OK;
}

void wake_feed(const int16_t *stereo, int frames)
{
    if (!s_data) {
        return;
    }
    while (frames > 0) {
        int n = s_feed_frames - s_feed_fill;
        if (n > frames) {
            n = frames;
        }
        memcpy(s_feed_buf + s_feed_fill * 2, stereo, n * 2 * sizeof(int16_t));   // [Mikrofon, Referenz]
        s_feed_fill += n;
        stereo += n * 2;
        frames -= n;
        if (s_feed_fill == s_feed_frames) {
            s_afe->feed(s_data, s_feed_buf);
            s_feed_fill = 0;
        }
    }
}

bool wake_take_detected(void)
{
    bool d = s_detected;
    s_detected = false;
    return d;
}

void wake_listen_start(int64_t now_ms)
{
    s_speech_seen = false;
    s_speech_ms = 0;
    s_listen_start_ms = now_ms;
}

int wake_listen_poll(int64_t now_ms)
{
    if (now_ms - s_listen_start_ms > MAX_LISTEN_MS) {
        return s_speech_seen ? 1 : 2;
    }
    if (!s_speech_seen) {
        return (now_ms - s_listen_start_ms > NO_SPEECH_MS) ? 2 : 0;
    }
    return (now_ms - s_last_speech_ms > SILENCE_MS) ? 1 : 0;
}
