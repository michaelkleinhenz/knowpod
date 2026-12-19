#pragma once

#if defined(BOARD_EPAPER_397)
#include "board_397.h"
#elif defined(BOARD_EPAPER_154)
#include "board_154.h"
#elif defined(BOARD_STICKY_397)
#include "board_sticky.h"
#else
#error "Define BOARD_EPAPER_397, BOARD_EPAPER_154 or BOARD_STICKY_397"
#endif

// Boards with the 480 x 800 portrait screen
#if defined(BOARD_EPAPER_397) || defined(BOARD_STICKY_397)
#define SCREEN_LARGE  1
#endif

// What the "Powered off" screen tells the user
#if defined(HAS_3KEYS)
#define POWER_ON_HINT  "Press a button to switch on"
#elif defined(SCREEN_LARGE)
#define POWER_ON_HINT  "Hold PWR to switch on"
#else
#define POWER_ON_HINT  "Hold PWR to turn on"
#endif
