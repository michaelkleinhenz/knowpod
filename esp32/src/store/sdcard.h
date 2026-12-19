#pragma once

#include "board.h"

// The SD card's file system: SD_MMC on the Waveshare 3.97" board, SD over the SPI bus
// shared with the e-paper on the 1.54" board (the ESP32-C6 has no SDMMC host) and on the
// reTerminal Sticky.
#ifdef SD_SPI
#include <SD.h>
#define SDCARD SD
#else
#include <SD_MMC.h>
#define SDCARD SD_MMC
#endif

// Mounts the card at /sdcard.
bool sdcard_begin();

bool sdcard_mounted();

// Free space on the mounted card in bytes, 0 without a card. Cached for a few seconds,
// since screens ask on every redraw.
uint64_t sdcard_free_bytes();
