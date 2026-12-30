#include "setup.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "display.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "setup";

#define MAX_NETWORKS 20
static char s_networks[MAX_NETWORKS][33];
static int s_network_count;
static volatile bool s_saved;

// ---------- Hilfen ----------

static void url_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') {
            *o++ = ' ';
        } else if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char hex[3] = {p[1], p[2], 0};
            *o++ = (char)strtol(hex, NULL, 16);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = '\0';
}

// Feld aus dem Formular holen. false, wenn es fehlt oder zu lang ist.
static bool form_field(const char *body, const char *key, char *out, size_t size)
{
    char raw[400];
    if (httpd_query_key_value(body, key, raw, sizeof(raw)) != ESP_OK) {
        out[0] = '\0';
        return false;
    }
    url_decode(raw);
    if (strlen(raw) >= size) {
        out[0] = '\0';
        return false;
    }
    strcpy(out, raw);
    return true;
}

static void send_escaped(httpd_req_t *req, const char *s)
{
    char buf[8];
    for (; *s; s++) {
        switch (*s) {
        case '<': httpd_resp_sendstr_chunk(req, "&lt;"); break;
        case '>': httpd_resp_sendstr_chunk(req, "&gt;"); break;
        case '&': httpd_resp_sendstr_chunk(req, "&amp;"); break;
        case '"': httpd_resp_sendstr_chunk(req, "&quot;"); break;
        default:
            buf[0] = *s;
            buf[1] = '\0';
            httpd_resp_sendstr_chunk(req, buf);
        }
    }
}

// ---------- Webseite ----------

static const char *PAGE_HEAD =
    "<!DOCTYPE html><html lang=\"de\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Sprachassistent einrichten</title><style>"
    "body{font-family:sans-serif;max-width:28em;margin:2em auto;padding:0 1em}"
    "label{display:block;margin-top:1em;font-weight:bold}"
    "input{width:100%;padding:.5em;box-sizing:border-box;font-size:1em}"
    "small{color:#666}button{margin-top:1.5em;padding:.7em 2em;font-size:1em}"
    "</style></head><body><h1>Sprachassistent</h1>";

static esp_err_t page_get(httpd_req_t *req)
{
    const device_config_t *c = config_get();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, "<form method=\"post\" action=\"/save\">"
                                  "<label for=\"ssid\">WLAN (nur 2,4 GHz)</label>"
                                  "<input id=\"ssid\" name=\"ssid\" list=\"nets\" maxlength=\"32\" required value=\"");
    send_escaped(req, c->ssid);
    httpd_resp_sendstr_chunk(req, "\"><datalist id=\"nets\">");
    for (int i = 0; i < s_network_count; i++) {
        httpd_resp_sendstr_chunk(req, "<option value=\"");
        send_escaped(req, s_networks[i]);
        httpd_resp_sendstr_chunk(req, "\">");
    }
    httpd_resp_sendstr_chunk(req, "</datalist>"
                                  "<label for=\"pass\">WLAN-Passwort</label>"
                                  "<input id=\"pass\" name=\"pass\" type=\"password\" maxlength=\"64\">");
    httpd_resp_sendstr_chunk(req, c->password[0] ? "<small>Leer lassen, um das gespeicherte Passwort zu behalten.</small>" : "");
    httpd_resp_sendstr_chunk(req, "<label for=\"url\">Server</label>"
                                  "<input id=\"url\" name=\"url\" maxlength=\"127\" required "
                                  "placeholder=\"ws://192.168.x.y:8765/ws\" value=\"");
    send_escaped(req, c->server_url);
    httpd_resp_sendstr_chunk(req, "\"><label for=\"token\">Geräte-Token</label>"
                                  "<input id=\"token\" name=\"token\" type=\"password\" maxlength=\"95\">");
    httpd_resp_sendstr_chunk(req, c->token[0] ? "<small>Leer lassen, um den gespeicherten Token zu behalten.</small>"
                                              : "<small>Wie DEVICE_TOKEN in server/.env</small>");
    httpd_resp_sendstr_chunk(req, "<button type=\"submit\">Speichern und neu starten</button></form></body></html>");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t send_message(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, text);
    httpd_resp_sendstr_chunk(req, "</body></html>");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t save_post(httpd_req_t *req)
{
    char body[1024];
    if (req->content_len >= sizeof(body)) {
        return send_message(req, "413 Payload Too Large", "<p>Eingabe zu lang.</p>");
    }
    int got = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) {
            return ESP_FAIL;
        }
        got += n;
    }
    body[got] = '\0';

    device_config_t c = *config_get();
    char pass[sizeof(c.password)], token[sizeof(c.token)];
    bool ok = form_field(body, "ssid", c.ssid, sizeof(c.ssid))
              && form_field(body, "url", c.server_url, sizeof(c.server_url));
    form_field(body, "pass", pass, sizeof(pass));
    form_field(body, "token", token, sizeof(token));
    memset(body, 0, sizeof(body));   // Passwort und Token nicht im Speicher liegen lassen
    if (!ok || !c.ssid[0]
        || (strncmp(c.server_url, "ws://", 5) != 0 && strncmp(c.server_url, "wss://", 6) != 0)) {
        return send_message(req, "400 Bad Request",
                            "<p>WLAN und Server (ws://...) sind nötig.</p><p><a href=\"/\">Zurück</a></p>");
    }
    if (pass[0]) {
        strcpy(c.password, pass);
    }
    if (token[0]) {
        strcpy(c.token, token);
    }
    memset(pass, 0, sizeof(pass));
    memset(token, 0, sizeof(token));
    if (config_save(&c) != ESP_OK) {
        return send_message(req, "500 Internal Server Error", "<p>Speichern fehlgeschlagen.</p>");
    }
    ESP_LOGI(TAG, "Einstellungen gespeichert");
    s_saved = true;
    return send_message(req, "200 OK", "<p>Gespeichert. Das Gerät startet neu und verbindet sich mit dem WLAN.</p>");
}

// ---------- Anzeige ----------

static void show(const char *ssid, const char *pass)
{
    display_fill_rect(0, 0, display_width(), display_height(), COLOR_BLACK);
    display_text(10, 10, "EINRICHTUNG", COLOR_YELLOW, COLOR_BLACK, 3);
    bool narrow = display_width() < 320;
    display_text(10, 50, narrow ? "1. WLAN:" : "1. MIT DEM WLAN VERBINDEN:", COLOR_GRAY, COLOR_BLACK, 2);
    display_text(10, 72, ssid, COLOR_WHITE, COLOR_BLACK, 2);
    display_text(10, 100, "PASSWORT:", COLOR_GRAY, COLOR_BLACK, 2);
    display_text(10, 122, pass, COLOR_WHITE, COLOR_BLACK, 3);
    display_text(10, 162, narrow ? "2. IM BROWSER:" : "2. IM BROWSER OEFFNEN:", COLOR_GRAY, COLOR_BLACK, 2);
    display_text(10, 184, "192.168.4.1", COLOR_WHITE, COLOR_BLACK, 2);
    display_text(10, 216, narrow ? "USB AB: ABBRECHEN" : "RESET: ABBRECHEN", COLOR_DGRAY, COLOR_BLACK, 2);
}

// ---------- Ablauf ----------

void setup_run(void)
{
    ESP_LOGI(TAG, "Einrichtung startet");
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    // Name aus der MAC-Adresse, Passwort zufällig und ohne verwechselbare Zeichen
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char ssid[24], pass[9];
    snprintf(ssid, sizeof(ssid), "ASSISTENT-%02X%02X", mac[4], mac[5]);
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    for (int i = 0; i < 8; i++) {
        pass[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
    }
    pass[8] = '\0';

    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(ssid);
    strlcpy((char *)ap.ap.password, pass, sizeof(ap.ap.password));
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ap.ap.channel = 1;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Netze in der Nähe für die Auswahlliste
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        uint16_t n = MAX_NETWORKS;
        wifi_ap_record_t *recs = calloc(MAX_NETWORKS, sizeof(*recs));
        if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
            for (int i = 0; i < n; i++) {
                const char *name = (const char *)recs[i].ssid;
                bool dup = !name[0];
                for (int j = 0; j < s_network_count && !dup; j++) {
                    dup = strcmp(s_networks[j], name) == 0;
                }
                if (!dup) {
                    strlcpy(s_networks[s_network_count++], name, sizeof(s_networks[0]));
                }
            }
        }
        free(recs);
    }
    ESP_LOGI(TAG, "%d Netze gefunden", s_network_count);

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.stack_size = 8192;
    httpd_handle_t server;
    ESP_ERROR_CHECK(httpd_start(&server, &hc));
    httpd_uri_t get = {.uri = "/", .method = HTTP_GET, .handler = page_get};
    httpd_uri_t post = {.uri = "/save", .method = HTTP_POST, .handler = save_post};
    httpd_register_uri_handler(server, &get);
    httpd_register_uri_handler(server, &post);

    show(ssid, pass);
    while (!s_saved) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    display_fill_rect(0, 0, display_width(), display_height(), COLOR_BLACK);
    display_text(10, 100, "GESPEICHERT", COLOR_GREEN, COLOR_BLACK, 3);
    display_text(10, 140, "STARTE NEU...", COLOR_GRAY, COLOR_BLACK, 2);
    vTaskDelay(pdMS_TO_TICKS(1500));   // Antwortseite noch ausliefern
    esp_restart();
}
