#include "audio.h"

#include "board.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include <math.h>
#include <string.h>

static const char *TAG = "audio";
static void set_volume_curve(void);

// Die Treiber in esp_codec_dev erwarten 8-Bit-I2C-Adressen.
#define ES8311_ADDR_8BIT (BOARD_I2C_ADDR_ES8311 << 1)
#define ES7210_ADDR_8BIT (BOARD_I2C_ADDR_ES7210 << 1)

#define MIC_GAIN_DB 30.0f

static esp_codec_dev_handle_t s_out;
static esp_codec_dev_handle_t s_in;

_Static_assert(BOARD_ADC_CH_MIC < BOARD_ADC_CH_REF, "audio_read liefert die Kanäle in aufsteigender Reihenfolge");
#define IN_MASK (ESP_CODEC_DEV_MAKE_CHANNEL_MASK(BOARD_ADC_CH_MIC) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(BOARD_ADC_CH_REF))

#if BOARD_HAS_RGB_LED
// Die WS2812 an GPIO 48 einmal ausschalten. Läuft, bevor der Codec Ton liefert,
// damit das kurze Umschalten des Verstärkers nicht zu hören ist.
static void rgb_led_off(void)
{
    led_strip_config_t cfg = {
        .strip_gpio_num = BOARD_RGB_LED,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    led_strip_rmt_config_t rmt = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
    };
    led_strip_handle_t strip;
    if (led_strip_new_rmt_device(&cfg, &rmt, &strip) != ESP_OK) {
        ESP_LOGW(TAG, "RGB-LED nicht ansteuerbar");
        return;
    }
    led_strip_clear(strip);
    vTaskDelay(pdMS_TO_TICKS(5));
    led_strip_del(strip);
}
#else
static void rgb_led_off(void) {}
#endif

static esp_err_t pa_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOARD_PA_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "PA-GPIO");
    gpio_set_level(BOARD_PA_EN, !BOARD_PA_ON);
    return ESP_OK;
}

static esp_err_t i2s_init(i2s_chan_handle_t *tx, i2s_chan_handle_t *rx)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.auto_clear_after_cb = true;   // ohne Daten Nullen senden statt alte Puffer
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, tx, rx), TAG, "I2S-Kanal");

    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BOARD_I2S_MCLK,
            .bclk = BOARD_I2S_BCLK,
            .ws = BOARD_I2S_WS,
            .dout = BOARD_I2S_DOUT,
            .din = BOARD_I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(*tx, &std), TAG, "I2S TX");

    // Aufnahme im TDM-Modus: Der ES7210 liefert 4 Kanäle, davon nutzen wir das Mikrofon und
    // das Lautsprechersignal als Referenz für die Echounterdrückung (Kanäle in board.h).
    // esp_codec_dev stellt Takt und Slots beim Öffnen passend ein.
    i2s_tdm_config_t tdm = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                                                        I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {
            .mclk = BOARD_I2S_MCLK,
            .bclk = BOARD_I2S_BCLK,
            .ws = BOARD_I2S_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = BOARD_I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_tdm_mode(*rx, &tdm), TAG, "I2S RX");
    return ESP_OK;
}

#if CONFIG_AUDIO_CHANNEL_PROBE
// Pegel aller vier Aufnahmekanäle erst in Stille, dann bei einem Ton aus dem Lautsprecher.
// Mikrofone hören beides leise, der Referenzkanal nur den Ton und den deutlich lauter.
static void probe_channels(const esp_codec_dev_sample_info_t *normal)
{
    esp_codec_dev_close(s_in);
    esp_codec_dev_sample_info_t all = *normal;
    all.channel_mask = 0x0F;
    if (esp_codec_dev_open(s_in, &all) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Kanaltest: öffnen fehlgeschlagen");
        esp_codec_dev_open(s_in, (esp_codec_dev_sample_info_t *)normal);
        return;
    }
    esp_codec_dev_set_out_vol(s_out, 40);
    enum { N = 320 };
    static int16_t out[N * AUDIO_CHANNELS], in[N * 4];
    for (int phase = 0; phase < 2; phase++) {
        double sum[4] = {0};
        int count = 0;
        for (int chunk = 0; chunk < 40; chunk++) {        // je 0,8 s
            for (int i = 0; i < N; i++) {
                int16_t v = phase ? (int16_t)(6000 * sinf(2 * (float)M_PI * 1000 * (chunk * N + i) / AUDIO_SAMPLE_RATE)) : 0;
                out[2 * i] = out[2 * i + 1] = v;
            }
            esp_codec_dev_write(s_out, out, sizeof(out));
            esp_codec_dev_read(s_in, in, sizeof(in));
            if (chunk < 15) {
                continue;                                  // Einschwingen nach dem Öffnen
            }
            for (int i = 0; i < N; i++) {
                for (int c = 0; c < 4; c++) {
                    sum[c] += (double)in[4 * i + c] * in[4 * i + c];
                }
            }
            count += N;
        }
        ESP_LOGI(TAG, "Kanaltest %s: K0 %.0f dBFS, K1 %.0f, K2 %.0f, K3 %.0f", phase ? "Ton   " : "Stille",
                 10 * log10(sum[0] / count / 32768.0 / 32768.0 + 1e-12), 10 * log10(sum[1] / count / 32768.0 / 32768.0 + 1e-12),
                 10 * log10(sum[2] / count / 32768.0 / 32768.0 + 1e-12), 10 * log10(sum[3] / count / 32768.0 / 32768.0 + 1e-12));
    }
    memset(out, 0, sizeof(out));
    esp_codec_dev_write(s_out, out, sizeof(out));
    esp_codec_dev_close(s_in);
    esp_codec_dev_open(s_in, (esp_codec_dev_sample_info_t *)normal);
}
#endif

// ES7210 anlegen und öffnen (alle vier Eingänge, ab drei schaltet der Treiber auf TDM).
// Bei einem Fehler wird alles wieder freigegeben, damit ein neuer Versuch sauber beginnt.
static esp_err_t open_input(i2c_master_bus_handle_t i2c_bus, const audio_codec_data_if_t *data_if,
                            esp_codec_dev_sample_info_t *in_fs)
{
    audio_codec_i2c_cfg_t in_i2c = {.port = 0, .addr = ES7210_ADDR_8BIT, .bus_handle = i2c_bus};
    const audio_codec_ctrl_if_t *in_ctrl = audio_codec_new_i2c_ctrl(&in_i2c);
    if (!in_ctrl) {
        return ESP_FAIL;
    }
    es7210_codec_cfg_t es7210 = {
        .ctrl_if = in_ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4,
    };
    const audio_codec_if_t *in_codec = es7210_codec_new(&es7210);
    if (in_codec) {
        esp_codec_dev_cfg_t in_cfg = {
            .dev_type = ESP_CODEC_DEV_TYPE_IN,
            .codec_if = in_codec,
            .data_if = data_if,
        };
        s_in = esp_codec_dev_new(&in_cfg);
        if (s_in && esp_codec_dev_open(s_in, in_fs) == ESP_CODEC_DEV_OK) {
            return ESP_OK;
        }
        if (s_in) {
            esp_codec_dev_delete(s_in);
            s_in = NULL;
        }
        audio_codec_delete_codec_if(in_codec);
    }
    audio_codec_delete_ctrl_if(in_ctrl);
    return ESP_FAIL;
}

esp_err_t audio_init(i2c_master_bus_handle_t i2c_bus)
{
    rgb_led_off();
    ESP_RETURN_ON_ERROR(pa_init(), TAG, "PA");

    i2s_chan_handle_t tx, rx;
    ESP_RETURN_ON_ERROR(i2s_init(&tx, &rx), TAG, "I2S");

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .tx_handle = tx,
        .rx_handle = rx,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();

    // Wiedergabe: ES8311. Den Verstärker schalten wir selbst (pa_pin = -1).
    audio_codec_i2c_cfg_t out_i2c = {.port = 0, .addr = ES8311_ADDR_8BIT, .bus_handle = i2c_bus};
    const audio_codec_ctrl_if_t *out_ctrl = audio_codec_new_i2c_ctrl(&out_i2c);
    es8311_codec_cfg_t es8311 = {
        .ctrl_if = out_ctrl,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1,
        .use_mclk = true,
    };
    const audio_codec_if_t *out_codec = es8311_codec_new(&es8311);
    ESP_RETURN_ON_FALSE(data_if && out_ctrl && out_codec, ESP_FAIL, TAG, "ES8311 nicht erreichbar");
    esp_codec_dev_cfg_t out_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = out_codec,
        .data_if = data_if,
    };
    s_out = esp_codec_dev_new(&out_cfg);

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = AUDIO_SAMPLE_RATE,
        .channel = AUDIO_CHANNELS,
        .bits_per_sample = 16,
    };
    ESP_RETURN_ON_FALSE(s_out && esp_codec_dev_open(s_out, &fs) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "ES8311 öffnen");

    // Aufnahme: ES7210. Er antwortet nach einem Neustart manchmal nicht auf Anhieb
    // (Waveshare 1.54, ohne Stromunterbrechung), deshalb mehrere Versuche.
    esp_codec_dev_sample_info_t in_fs = {
        .sample_rate = AUDIO_SAMPLE_RATE,
        .channel = 4,
        .channel_mask = IN_MASK,
        .bits_per_sample = 16,
    };
    esp_err_t in_err = ESP_FAIL;
    for (int attempt = 1; attempt <= 5 && in_err != ESP_OK; attempt++) {
        if (attempt > 1) {
            ESP_LOGW(TAG, "ES7210 antwortet nicht, Versuch %d", attempt);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        in_err = open_input(i2c_bus, data_if, &in_fs);
    }
    ESP_RETURN_ON_ERROR(in_err, TAG, "ES7210 öffnen");
    set_volume_curve();   // erst nach dem Öffnen möglich

    // Verstärker einmal einschalten und anlassen (siehe board_lafvin.h zur LED)
    gpio_set_level(BOARD_PA_EN, BOARD_PA_ON);
#if CONFIG_AUDIO_CHANNEL_PROBE
    probe_channels(&in_fs);
#endif
    // Verstärkung nur für das Mikrofon, die Referenz bleibt auf dem Standardwert
    esp_codec_dev_set_in_channel_gain(s_in, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(BOARD_ADC_CH_MIC), MIC_GAIN_DB);
    ESP_LOGI(TAG, "Audio bereit: %d Hz, 16 Bit, Aufnahme Mikrofon + Referenz, Mikrofonverstärkung %.0f dB",
             AUDIO_SAMPLE_RATE, MIC_GAIN_DB);
    return ESP_OK;
}

// Lautstärkekurve: Die Standardkurve (1..100 = -49,5..0 dB) lässt die untere Hälfte fast
// unhörbar (Etappe 2). Diese reicht nur bis -30 dB herunter und steigt unten schneller.
static esp_codec_dev_vol_map_t s_curve_points[] = {
    {.vol = 1, .db_value = -30.0f},
    {.vol = 25, .db_value = -18.0f},
    {.vol = 50, .db_value = -10.0f},
    {.vol = 75, .db_value = -4.0f},
    {.vol = 100, .db_value = 0.0f},
};

static void set_volume_curve(void)
{
    esp_codec_dev_vol_curve_t curve = {
        .vol_map = s_curve_points,
        .count = sizeof(s_curve_points) / sizeof(s_curve_points[0]),
    };
    if (esp_codec_dev_set_vol_curve(s_out, &curve) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Lautstärkekurve nicht gesetzt, nehme die Standardkurve");
    }
}

esp_err_t audio_set_volume(int volume)
{
    return esp_codec_dev_set_out_vol(s_out, volume) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_write(const int16_t *stereo, size_t frames)
{
    int ret = esp_codec_dev_write(s_out, (void *)stereo, frames * AUDIO_CHANNELS * sizeof(int16_t));
    return ret == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_read(int16_t *stereo, size_t frames)
{
    int ret = esp_codec_dev_read(s_in, stereo, frames * AUDIO_CHANNELS * sizeof(int16_t));
    return ret == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}
