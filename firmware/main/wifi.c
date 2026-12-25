#include "wifi.h"

#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "secrets_gen.h"

static const char *TAG = "wlan";

static volatile bool s_connected;
static char s_ip[16];
static esp_timer_handle_t s_retry_timer;
static int s_retry_delay_ms = 1000;

static void retry_cb(void *arg)
{
    ESP_LOGI(TAG, "Verbinde erneut");
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        s_connected = false;
        s_ip[0] = '\0';
        ESP_LOGW(TAG, "Getrennt (Grund %d), neuer Versuch in %d ms", d->reason, s_retry_delay_ms);
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_delay_ms * 1000);
        s_retry_delay_ms = s_retry_delay_ms * 2 > 30000 ? 30000 : s_retry_delay_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_retry_delay_ms = 1000;
        ESP_LOGI(TAG, "Verbunden, IP %s", s_ip);
    }
}

esp_err_t wifi_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // nur die NVS-Partition neu anlegen, nicht den ganzen Flash
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS löschen");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "NVS");

    // Der WLAN-Treiber schreibt auf INFO den Netzwerknamen ins Log, deshalb leiser
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "Event-Loop");
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "WLAN-Init");

    esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_retry_timer), TAG, "Timer");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "Handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "Handler");

    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, SECRET_WIFI_SSID, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, SECRET_WIFI_PASSWORD, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Modus");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &cfg), TAG, "Konfiguration");
    // Kein Stromsparen: Das Gerät hängt am Netzteil, und Stromsparen verzögert Empfang.
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "Stromsparen");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Start");
    ESP_LOGI(TAG, "WLAN gestartet");   // SSID und Passwort nicht ins Log
    return ESP_OK;
}

bool wifi_is_connected(void)
{
    return s_connected;
}

int wifi_rssi(void)
{
    int rssi = 0;
    if (s_connected && esp_wifi_sta_get_rssi(&rssi) == ESP_OK) {
        return rssi;
    }
    return 0;
}

const char *wifi_ip(void)
{
    return s_ip;
}
