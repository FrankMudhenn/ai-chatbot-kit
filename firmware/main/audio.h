#pragma once
#include <stddef.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

// Einheitliches Format auf dem I2S-Bus: 16 kHz, 16 Bit, Stereo (L/R verschränkt).
#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNELS    2

// Schaltet zuerst die RGB-LED aus (teilt sich GPIO 48 mit dem Verstärker),
// richtet dann I2S, ES8311 (Wiedergabe) und ES7210 (Aufnahme) ein und
// schaltet den Verstärker dauerhaft ein.
esp_err_t audio_init(i2c_master_bus_handle_t i2c_bus);

// Lautstärke 0..100 (ES8311, 0,5 dB je Schritt, 100 = 0 dB)
esp_err_t audio_set_volume(int volume);

// Blockierend. frames = Abtastpaare. Wiedergabe: L/R. Aufnahme: [Mikrofon, Lautsprecher-Referenz].
esp_err_t audio_write(const int16_t *stereo, size_t frames);
esp_err_t audio_read(int16_t *stereo, size_t frames);
