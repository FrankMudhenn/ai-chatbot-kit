#include "ota.h"
#include "board.h"
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota";
static volatile bool s_running, s_failed;
static volatile int s_progress = -1;
static char s_auth[128];

void ota_mark_valid(void)
{
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK
        && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "Neue Firmware bestätigt");
    }
}

static esp_err_t add_auth(esp_http_client_handle_t client)
{
    return esp_http_client_set_header(client, "Authorization", s_auth);
}

// ws://host:port/ws  ->  http://host:port/firmware/<board>.bin
static bool build_url(char *out, size_t size)
{
    const char *url = config_get()->server_url;
    const char *rest;
    const char *scheme;
    if (strncmp(url, "ws://", 5) == 0) {
        rest = url + 5;
        scheme = "http://";
    } else if (strncmp(url, "wss://", 6) == 0) {
        rest = url + 6;
        scheme = "https://";
    } else {
        return false;
    }
    size_t host_len = strcspn(rest, "/");
    return snprintf(out, size, "%s%.*s/firmware/" BOARD_NAME ".bin", scheme, (int)host_len, rest) < (int)size;
}

static void ota_task(void *arg)
{
    char url[160];
    esp_err_t err = ESP_FAIL;
    if (!build_url(url, sizeof(url))) {
        ESP_LOGE(TAG, "Serveradresse unbrauchbar");
        goto fail;
    }
    snprintf(s_auth, sizeof(s_auth), "Bearer %s", config_get()->token);
    esp_http_client_config_t http = {
        .url = url,
        .timeout_ms = 15000,
        .keep_alive_enable = true,
        .buffer_size = 4096,
    };
    esp_https_ota_config_t cfg = {
        .http_config = &http,
        .http_client_init_cb = add_auth,
    };
    esp_https_ota_handle_t h = NULL;
    ESP_LOGI(TAG, "Update startet");   // URL nicht ins Log (enthält die Serveradresse)
    err = esp_https_ota_begin(&cfg, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Start fehlgeschlagen: %s", esp_err_to_name(err));
        goto fail;
    }
    esp_app_desc_t desc;
    if (esp_https_ota_get_img_desc(h, &desc) == ESP_OK) {
        ESP_LOGI(TAG, "Neue Version %s (läuft: %s)", desc.version, esp_app_get_description()->version);
    }
    int size = esp_https_ota_get_image_size(h);
    while ((err = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int read = esp_https_ota_get_image_len_read(h);
        s_progress = size > 0 ? read * 100 / size : -1;
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        ESP_LOGE(TAG, "Download fehlgeschlagen: %s", esp_err_to_name(err));
        esp_https_ota_abort(h);
        goto fail;
    }
    err = esp_https_ota_finish(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Image ungültig: %s", esp_err_to_name(err));
        goto fail;
    }
    ESP_LOGI(TAG, "Update fertig, starte neu");
    s_progress = 100;
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();

fail:
    memset(s_auth, 0, sizeof(s_auth));
    s_failed = true;
    s_running = false;
    vTaskDelete(NULL);
}

void ota_start(void)
{
    if (s_running) {
        return;
    }
    s_running = true;
    s_failed = false;
    s_progress = 0;
    if (xTaskCreate(ota_task, "ota", 8192, NULL, 4, NULL) != pdPASS) {
        s_running = false;
        s_failed = true;
    }
}

bool ota_running(void)
{
    return s_running;
}

int ota_progress(void)
{
    return s_progress;
}

bool ota_failed(void)
{
    bool f = s_failed;
    s_failed = false;
    return f;
}
