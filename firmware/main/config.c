#include "config.h"
#include <string.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "secrets_gen.h"

static const char *TAG = "config";
static device_config_t s_cfg;

#define SETUP_MAGIC 0x53455455u
static RTC_NOINIT_ATTR uint32_t s_setup_flag;

static void load_str(nvs_handle_t h, const char *key, char *out, size_t size, const char *fallback)
{
    size_t len = size;
    if (h == 0 || nvs_get_str(h, key, out, &len) != ESP_OK) {
        strlcpy(out, fallback, size);
    }
}

esp_err_t config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // nur die NVS-Partition neu anlegen, nicht den ganzen Flash
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS löschen");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "NVS");

    nvs_handle_t h = 0;
    if (nvs_open("config", NVS_READONLY, &h) != ESP_OK) {
        h = 0;
    }
    load_str(h, "ssid", s_cfg.ssid, sizeof(s_cfg.ssid), SECRET_WIFI_SSID);
    load_str(h, "pass", s_cfg.password, sizeof(s_cfg.password), SECRET_WIFI_PASSWORD);
    load_str(h, "url", s_cfg.server_url, sizeof(s_cfg.server_url), SECRET_SERVER_URL);
    load_str(h, "token", s_cfg.token, sizeof(s_cfg.token), SECRET_DEVICE_TOKEN);
    if (h) {
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Einstellungen %s", h ? "aus dem NVS" : "aus dem Build");   // Werte nicht ins Log
    return ESP_OK;
}

const device_config_t *config_get(void)
{
    return &s_cfg;
}

bool config_complete(void)
{
    return s_cfg.ssid[0] && s_cfg.server_url[0];
}

esp_err_t config_save(const device_config_t *cfg)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open("config", NVS_READWRITE, &h), TAG, "öffnen");
    esp_err_t err = nvs_set_str(h, "ssid", cfg->ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", cfg->password);
    if (err == ESP_OK) err = nvs_set_str(h, "url", cfg->server_url);
    if (err == ESP_OK) err = nvs_set_str(h, "token", cfg->token);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        s_cfg = *cfg;
    }
    return err;
}

void config_request_setup(void)
{
    s_setup_flag = SETUP_MAGIC;
}

bool config_setup_requested(void)
{
    bool r = s_setup_flag == SETUP_MAGIC;
    s_setup_flag = 0;
    return r;
}
