#pragma once
// Alle Pins und Hardwareangaben des LAFVIN AI Chatbot Kits an einer Stelle.
// Nicht direkt einbinden, sondern board.h.
// Quelle: LAFVIN-Doku (Breadboard-Tabelle) und Quellprojekt, am Gerät in Etappe 1 zu prüfen.

#include "driver/gpio.h"

#define BOARD_NAME           "lafvin"      // wählt auf dem Server das Firmware-Image
#define BOARD_DEVICE_NAME    "lafvin-s3"   // Name beim Anmelden (Gesprächsverlauf je Gerät)

// --- Display ST7789, SPI ---
#define BOARD_LCD_SCK        GPIO_NUM_41
#define BOARD_LCD_MOSI       GPIO_NUM_40
#define BOARD_LCD_CS         GPIO_NUM_47
#define BOARD_LCD_DC         GPIO_NUM_39
#define BOARD_LCD_BL         GPIO_NUM_42
#define BOARD_LCD_RST        GPIO_NUM_NC   // hängt am RST des Boards
#define BOARD_LCD_BL_ON      1             // Pegel für Hintergrundlicht an
#define BOARD_LCD_PCLK_HZ    (40 * 1000 * 1000)

// Native Auflösung des Panels (hochkant) und Darstellung im Querformat.
// Stimmen Farben oder Ausrichtung nicht, nur hier ändern.
#define BOARD_LCD_NATIVE_W   240
#define BOARD_LCD_NATIVE_H   320
#define BOARD_LCD_SWAP_XY    1
#define BOARD_LCD_MIRROR_X   1
#define BOARD_LCD_MIRROR_Y   0
#define BOARD_LCD_INVERT     1             // die meisten ST7789-Panels brauchen invertierte Farben
#define BOARD_LCD_BGR        0             // 1, wenn Rot und Blau vertauscht sind

#if BOARD_LCD_SWAP_XY
#define BOARD_LCD_W BOARD_LCD_NATIVE_H
#define BOARD_LCD_H BOARD_LCD_NATIVE_W
#else
#define BOARD_LCD_W BOARD_LCD_NATIVE_W
#define BOARD_LCD_H BOARD_LCD_NATIVE_H
#endif

// --- I2C (Steuerung der Audio-Codecs) ---
#define BOARD_I2C_SDA        GPIO_NUM_1
#define BOARD_I2C_SCL        GPIO_NUM_2
#define BOARD_I2C_ADDR_ES8311 0x18         // 7 Bit
#define BOARD_I2C_ADDR_ES7210 0x41         // 7 Bit

// --- I2S (Audio), ab Etappe 2 ---
#define BOARD_I2S_MCLK       GPIO_NUM_38
#define BOARD_I2S_BCLK       GPIO_NUM_14
#define BOARD_I2S_WS         GPIO_NUM_13
#define BOARD_I2S_DOUT       GPIO_NUM_45   // ESP -> Lautsprecher-Codec (Strapping-Pin!)
#define BOARD_I2S_DIN        GPIO_NUM_12   // Mikrofon-Codec -> ESP

// Kanäle im TDM-Strom des ES7210 (am Gerät gemessen, Etappe 6)
#define BOARD_ADC_CH_MIC     0
#define BOARD_ADC_CH_REF     1             // Lautsprechersignal für die Echounterdrückung

// --- Verstärker ---
// Achtung: An GPIO 48 hängt auch die WS2812-RGB-LED der Hauptplatine (am Gerät
// geprüft). Jeder Pegelwechsel an PA_EN ist für die LED ein Datenbit, und Daten
// an die LED schalten den Verstärker kurz. Deshalb die LED beim Start einmal
// ausschalten, solange der Verstärker stumm ist, und PA_EN danach selten umschalten.
#define BOARD_PA_EN          GPIO_NUM_48
#define BOARD_PA_ON          1
#define BOARD_RGB_LED        GPIO_NUM_48   // WS2812, teilt sich den Pin mit PA_EN
#define BOARD_HAS_RGB_LED    1

// --- Tasten, aktiv low ---
// BOOT: halten = sprechen; UP/DOWN: tippen = Lautstärke, halten = sprechen,
// beide 3 s = Einrichtung
#define BOARD_BTN_BOOT       GPIO_NUM_0
#define BOARD_BTN_UP         GPIO_NUM_20   // zugleich USB D+
#define BOARD_BTN_DOWN       GPIO_NUM_19   // zugleich USB D-
