#include "net.h"
#include "board.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "config.h"
#include "esp_app_desc.h"
#include "esp_mac.h"

static const char *TAG = "net";

#define TX_BUF_BYTES   (32 * 1024)   // 1 s Ton
#define TX_CHUNK_BYTES 640           // 20 ms
#define TEXT_MAX       1024

static esp_websocket_client_handle_t s_ws;
static QueueHandle_t s_events;
static StreamBufferHandle_t s_rx_audio;
static StreamBufferHandle_t s_tx_audio;
static QueueHandle_t s_tx_ctrl;      // char* (malloc), Besitz geht an den Sende-Task
static volatile bool s_connected;
static net_stats_t s_stats;

static uint8_t s_cur_op;             // Opcode der laufenden Nachricht (für Fortsetzungen)
static char s_text[TEXT_MAX + 1];
static int s_text_len;

static void post_text(net_event_kind_t kind, int value, const char *text)
{
    net_event_t ev = {.kind = kind, .value = value};
    if (text) {
        strlcpy(ev.text, text, sizeof(ev.text));
    }
    xQueueSend(s_events, &ev, 0);
}

static void post(net_event_kind_t kind, int value)
{
    post_text(kind, value, NULL);
}

static void handle_text(const char *text)
{
    cJSON *root = cJSON_Parse(text);
    if (!root) {
        ESP_LOGW(TAG, "Ungültiges JSON vom Server");
        return;
    }
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (cJSON_IsString(type)) {
        if (strcmp(type->valuestring, "audio_end") == 0) {
            post(NET_EV_AUDIO_END, 0);
        } else if (strcmp(type->valuestring, "pong") == 0) {
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "t");
            if (cJSON_IsNumber(t)) {
                int64_t now = esp_timer_get_time() / 1000;
                post(NET_EV_PONG, (int)(now - (int64_t)t->valuedouble));
            }
        } else if (strcmp(type->valuestring, "transcript") == 0) {
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
            if (cJSON_IsString(text)) {
                post_text(NET_EV_TRANSCRIPT, 0, text->valuestring);
            }
        } else if (strcmp(type->valuestring, "reply") == 0) {
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
            if (cJSON_IsString(text)) {
                post_text(NET_EV_REPLY, 0, text->valuestring);
            }
        } else if (strcmp(type->valuestring, "error") == 0) {
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "message");
            post_text(NET_EV_ERROR, 0, cJSON_IsString(text) ? text->valuestring : "");
        } else if (strcmp(type->valuestring, "state") == 0) {
            const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "state");
            if (cJSON_IsString(st) && strcmp(st->valuestring, "speaking") == 0) {
                post(NET_EV_SPEAKING, 0);
            }
        } else if (strcmp(type->valuestring, "ota") == 0) {
            const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
            post_text(NET_EV_OTA, 0, cJSON_IsString(ver) ? ver->valuestring : "");
        } else if (strcmp(type->valuestring, "hello") == 0) {
            ESP_LOGI(TAG, "Server meldet sich");
        } else {
            ESP_LOGI(TAG, "Nachricht vom Typ %s ignoriert", type->valuestring);
        }
    }
    cJSON_Delete(root);
}

static void on_ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_connected = true;
        ESP_LOGI(TAG, "Mit Server verbunden");
        {
            // Kennung aus der MAC-Adresse, damit gleiche Boards unterscheidbar sind;
            // den Namen (etwa den Raum) vergibt der Server über server/devices.json
            uint8_t mac[6] = {0};
            esp_read_mac(mac, ESP_MAC_WIFI_STA);
            char hello[256];
            snprintf(hello, sizeof(hello),
                     "{\"type\":\"hello\",\"device\":\"" BOARD_NAME "-%02x%02x\",\"board\":\"" BOARD_NAME "\","
                     "\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"fw\":\"%s\","
                     "\"audio\":{\"format\":\"pcm_s16le\",\"rate\":16000,\"channels\":1}}",
                     mac[4], mac[5], mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                     esp_app_get_description()->version);
            net_send_json(hello);
        }
        post(NET_EV_CONNECTED, 0);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        if (s_connected) {
            ESP_LOGW(TAG, "Verbindung zum Server getrennt");
        }
        s_connected = false;
        post(NET_EV_DISCONNECTED, 0);
        break;
    case WEBSOCKET_EVENT_ERROR:
        if (d && d->error_handle.esp_ws_handshake_status_code == 401) {
            ESP_LOGE(TAG, "Server lehnt das Token ab (401)");
        }
        break;
    case WEBSOCKET_EVENT_DATA: {
        if (d->op_code != 0) {
            s_cur_op = d->op_code;
            if (d->payload_offset == 0) {
                s_text_len = 0;
            }
        }
        if (s_cur_op == 0x2 && d->data_len > 0) {          // binär: Ton
            size_t n = xStreamBufferSend(s_rx_audio, d->data_ptr, d->data_len, 0);
            s_stats.rx_bytes += d->data_len;
            s_stats.rx_dropped += d->data_len - n;
        } else if (s_cur_op == 0x1 && d->data_len > 0) {   // Text: JSON
            int n = d->data_len;
            if (s_text_len + n > TEXT_MAX) {
                n = TEXT_MAX - s_text_len;
            }
            memcpy(s_text + s_text_len, d->data_ptr, n);
            s_text_len += n;
            if (d->fin && d->payload_offset + d->data_len >= d->payload_len) {
                s_text[s_text_len] = '\0';
                handle_text(s_text);
                s_text_len = 0;
            }
        }
        break;
    }
    default:
        break;
    }
}

// Sendet zuerst allen eingereihten Ton, dann Steuernachrichten. So kommt z. B.
// audio_end garantiert nach dem letzten Tonblock an.
static void sender_task(void *arg)
{
    static uint8_t chunk[TX_CHUNK_BYTES];
    while (true) {
        size_t n = xStreamBufferReceive(s_tx_audio, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
        if (n > 0) {
            if (s_connected && esp_websocket_client_send_bin(s_ws, (const char *)chunk, n, pdMS_TO_TICKS(1000)) == (int)n) {
                s_stats.tx_bytes += n;
            } else {
                s_stats.tx_dropped += n;
            }
            continue;
        }
        char *msg;
        if (xQueueReceive(s_tx_ctrl, &msg, 0)) {
            if (s_connected) {
                esp_websocket_client_send_text(s_ws, msg, strlen(msg), pdMS_TO_TICKS(1000));
            }
            free(msg);
        }
    }
}

esp_err_t net_start(QueueHandle_t events, StreamBufferHandle_t rx_audio)
{
    s_events = events;
    s_rx_audio = rx_audio;
    s_tx_audio = xStreamBufferCreateWithCaps(TX_BUF_BYTES, 1, MALLOC_CAP_SPIRAM);
    s_tx_ctrl = xQueueCreate(8, sizeof(char *));
    ESP_RETURN_ON_FALSE(s_tx_audio && s_tx_ctrl, ESP_ERR_NO_MEM, TAG, "kein Speicher");

    static char headers[160];
    snprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\n", config_get()->token);
    esp_websocket_client_config_t cfg = {
        .uri = config_get()->server_url,
        .headers = headers,
        .reconnect_timeout_ms = 3000,
        .network_timeout_ms = 5000,
        .buffer_size = 4096,
        .task_stack = 6144,
        .ping_interval_sec = 10,
    };
    s_ws = esp_websocket_client_init(&cfg);
    ESP_RETURN_ON_FALSE(s_ws, ESP_FAIL, TAG, "WebSocket-Init");
    ESP_RETURN_ON_ERROR(esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, on_ws_event, NULL), TAG, "Events");
    ESP_RETURN_ON_ERROR(esp_websocket_client_start(s_ws), TAG, "Start");
    xTaskCreate(sender_task, "net_tx", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "WebSocket-Client gestartet");   // URL und Token nicht ins Log
    return ESP_OK;
}

bool net_is_connected(void)
{
    return s_connected;
}

size_t net_send_audio(const int16_t *mono, size_t samples)
{
    size_t bytes = samples * sizeof(int16_t);
    size_t n = xStreamBufferSend(s_tx_audio, mono, bytes, 0);
    s_stats.tx_dropped += bytes - n;
    return n / sizeof(int16_t);
}

void net_send_json(const char *json)
{
    char *copy = strdup(json);
    if (copy && xQueueSend(s_tx_ctrl, &copy, 0) != pdTRUE) {
        free(copy);
    }
}

void net_send_ping(void)
{
    char msg[64];
    snprintf(msg, sizeof(msg), "{\"type\":\"ping\",\"t\":%lld", (long long)(esp_timer_get_time() / 1000));
    strlcat(msg, "}", sizeof(msg));
    net_send_json(msg);
}

net_stats_t net_stats(void)
{
    return s_stats;
}

void net_reset_stats(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
}
