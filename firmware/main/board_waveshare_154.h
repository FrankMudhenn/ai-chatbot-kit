#pragma once
// Pins und Hardwareangaben des Waveshare ESP32-S3-Touch-LCD-1.54 (im Gehäuse, drei Tasten).
// Nicht direkt einbinden, sondern board.h.
// Quellen: Waveshare-Doku (Pinbelegung) und Schaltplan, abgeglichen mit der
// Board-Konfiguration im Projekt xiaozhi-esp32 (MIT, nur Fakten übernommen).

#include "driver/gpio.h"

#define BOARD_NAME           "ws154"
#define BOARD_DEVICE_NAME    "ws154-s3"

// --- Display ST7789, SPI, 240 x 240 ---
#define BOARD_LCD_SCK        GPIO_NUM_38
#define BOARD_LCD_MOSI       GPIO_NUM_39
#define BOARD_LCD_CS         GPIO_NUM_21
#define BOARD_LCD_DC         GPIO_NUM_45   // Strapping-Pin
#define BOARD_LCD_BL         GPIO_NUM_46   // N-MOSFET mit Pull-down: high = an
#define BOARD_LCD_RST        GPIO_NUM_40
#define BOARD_LCD_BL_ON      1
#define BOARD_LCD_PCLK_HZ    (40 * 1000 * 1000)

#define BOARD_LCD_NATIVE_W   240
#define BOARD_LCD_NATIVE_H   240
#define BOARD_LCD_SWAP_XY    0
#define BOARD_LCD_MIRROR_X   0
#define BOARD_LCD_MIRROR_Y   0
#define BOARD_LCD_INVERT     1
#define BOARD_LCD_BGR        0

#define BOARD_LCD_W BOARD_LCD_NATIVE_W
#define BOARD_LCD_H BOARD_LCD_NATIVE_H

// --- Touch: CST816 am I2C-Bus der Codecs; zweimal Tippen weckt ihn und startet die Aufnahme
#define BOARD_HAS_TOUCH      1
#define BOARD_TOUCH_INT      GPIO_NUM_48   // low, solange berührt (Impulse)
#define BOARD_TOUCH_RST      GPIO_NUM_47   // aktiv low
#define BOARD_I2C_ADDR_TOUCH 0x15

// --- I2C: Codecs, Touch, IMU ---
#define BOARD_I2C_SDA        GPIO_NUM_42
#define BOARD_I2C_SCL        GPIO_NUM_41
#define BOARD_I2C_ADDR_ES8311 0x18         // CE über 10k an Masse
#define BOARD_I2C_ADDR_ES7210 0x40         // AD0 und AD1 an Masse

// --- I2S ---
#define BOARD_I2S_MCLK       GPIO_NUM_8
#define BOARD_I2S_BCLK       GPIO_NUM_9
#define BOARD_I2S_WS         GPIO_NUM_10
#define BOARD_I2S_DOUT       GPIO_NUM_12   // ESP -> ES8311 (DSDIN)
#define BOARD_I2S_DIN        GPIO_NUM_11   // ES7210 (ASDOUT) -> ESP

// Mikrofone an MIC1 und MIC2, Lautsprecherausgang über ein Teilernetz an MIC3 (Schaltplan,
// Block "AEC"). Im TDM-Strom kommen die Kanäle als MIC1, MIC3, MIC2, MIC4 an
// (am Gerät gemessen mit CONFIG_AUDIO_CHANNEL_PROBE: Ton auf K0 und K2 -35 dBFS,
// K1 -54 dBFS, K3 -95 dBFS), wie beim LAFVIN-Kit.
#define BOARD_ADC_CH_MIC     0
#define BOARD_ADC_CH_REF     1

// --- Verstärker NS4150B, CTRL mit Pull-down ---
#define BOARD_PA_EN          GPIO_NUM_7
#define BOARD_PA_ON          1

// --- Tasten, aktiv low (Pull-up, drücken = Masse) ---
// Mitte (PWR): halten = sprechen; Plus/Minus: tippen = Lautstärke, beide 3 s = Einrichtung.
// GPIO 2 (BAT_EN) bleibt unberührt: kein Akku, bei USB-Strom ohne Wirkung.
#define BOARD_BTN_BOOT       GPIO_NUM_5    // mittlere Taste (PWR)
#define BOARD_BTN_UP         GPIO_NUM_4    // Plus
#define BOARD_BTN_DOWN       GPIO_NUM_0    // Minus, zugleich BOOT
