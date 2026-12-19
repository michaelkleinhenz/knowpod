#pragma once

// Pin map of the Seeed Studio reTerminal Sticky (3.97" e-paper with touch)
// (see github.com/Seeed-Projects/OSHW-reTerminal-Sticky, examples/esp-idf/*/pin_config.h)
// SoC: ESP32-S3R8 (8 MB octal PSRAM), 32 MB flash

// The board stays on only while the firmware holds the power latch
#define PIN_POWER_HOLD  45
#define PIN_POWER_LOCK  46
#define PIN_VBUS_DET    9    // high while USB power is present
#define PIN_CHG_EN      39   // low: the BQ25616 charger may charge
#define PIN_CHG_STATE   40   // low while charging

// Sensor I2C bus: BQ27220 fuel gauge, PCF8563 RTC, SHT40, LSM6DS3TR-C
#define PIN_I2C_SDA   1
#define PIN_I2C_SCL   0
#define BQ27220_ADDR  0x55
#define SHT40_ADDR    0x44

// Touch I2C bus (GT911), on the second I2C controller (Wire1)
#define PIN_TP_SDA    3
#define PIN_TP_SCL    2
#define PIN_TP_INT    21
#define PIN_TP_RST    41
#define PIN_TP_EN     42
#define HAS_TOUCH     1
#define LIGHT_UI      1    // thin lines, light fonts, pill buttons

// PDM microphone; no speaker, only a buzzer
#define PIN_MIC_CLK   19
#define PIN_MIC_DATA  20
#define PIN_MIC_EN    38
#define MIC_PDM       1
#define MIC_GAIN      4    // the PDM mic is quiet: samples are amplified this much
#define PIN_BUZZER    48

// Recordings are encoded to MP3 while recording (lib/shine): ~14 MB per hour
// instead of ~115 MB of WAV
#define REC_MP3           1
#define MP3_BITRATE_KBPS  32

// SPI bus shared by the e-paper and the SD card
#define PIN_SPI_SCK   13
#define PIN_SPI_MOSI  14
#define PIN_SPI_MISO  12

// SD card (SPI mode)
#define PIN_SD_CS     8
#define PIN_SD_EN     10   // high: the slot is powered
#define PIN_SD_DET    11   // low: a card is inserted
#define SD_SPI        1

// E-paper: 800x480 black/white panel, SSD1677 or SSD2677 controller (told apart at start)
#define PIN_EPD_SCK   PIN_SPI_SCK
#define PIN_EPD_MOSI  PIN_SPI_MOSI
#define PIN_EPD_CS    15
#define PIN_EPD_DC    16
#define PIN_EPD_RST   17
#define PIN_EPD_BUSY  18
#define PIN_EPD_EN    47   // panel supply

// Buttons, all active low and able to wake the chip from deep sleep:
//   AI (front, also power)  → BTN_OK
//   Up / Down (side)        → BTN_UP / BTN_DOWN
#define PIN_KEY_OK    4
#define PIN_KEY_UP    5
#define PIN_KEY_DOWN  6
#define HAS_3KEYS     1

// Core that runs loop(); tasks that must keep up with it are pinned here
#define LOOP_CORE  1
