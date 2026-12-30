#pragma once
// Wählt die Hardware. Einstellen mit idf.py menuconfig (Sprachassistent -> Board)
// oder über sdkconfig.defaults.<board>, siehe README.

#include "sdkconfig.h"

#if CONFIG_BOARD_WAVESHARE_154
#include "board_waveshare_154.h"
#else
#include "board_lafvin.h"
#endif

#ifndef BOARD_HAS_TOUCH
#define BOARD_HAS_TOUCH 0
#endif
#ifndef BOARD_HAS_RGB_LED
#define BOARD_HAS_RGB_LED 0
#endif
