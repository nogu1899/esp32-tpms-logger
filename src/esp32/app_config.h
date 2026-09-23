#pragma once

#include <cstdint>

// ==================================================
// Waveshare ESP32-S3-Touch-LCD-3.5
// ==================================================

constexpr int LCD_PHYS_WIDTH  = 320;
constexpr int LCD_PHYS_HEIGHT = 480;

constexpr int SCREEN_WIDTH  = 480;
constexpr int SCREEN_HEIGHT = 320;

constexpr int GFX_BL = 6;

constexpr int SPI_MISO = 2;
constexpr int SPI_MOSI = 1;
constexpr int SPI_SCLK = 5;

constexpr int LCD_CS  = -1;
constexpr int LCD_DC  = 3;
constexpr int LCD_RST = -1;

constexpr int I2C_SDA = 8;
constexpr int I2C_SCL = 7;

// ==================================================
// On-board TF / microSD (SD_MMC 1-bit mode)
//
// Waveshare official example for ESP32-S3-Touch-LCD-3.5:
//   CLK = GPIO11
//   CMD = GPIO10
//   D0  = GPIO9
// ==================================================

constexpr int SD_MMC_CLK_PIN = 11;
constexpr int SD_MMC_CMD_PIN = 10;
constexpr int SD_MMC_D0_PIN  = 9;

// ==================================================
// RaceBox Micro
// ==================================================

constexpr char RACEBOX_NAME_PREFIX[] =
    "RaceBox Micro ";

constexpr char RACEBOX_SERVICE_UUID[] =
    "00001101-0000-1000-8000-00805F9B34FB";

constexpr char RACEBOX_TX_UUID[] =
    "00001103-0000-1000-8000-00805F9B34FB";

constexpr uint32_t BLE_SCAN_TIME_MS = 8000;

// ==================================================
// LVGL
// ==================================================

constexpr int LVGL_DRAW_BUFFER_LINES = 40;

// ==================================================
// Time zone
// ==================================================

// Japan Standard Time = UTC + 9 hours
constexpr int JST_OFFSET_HOURS = 9;

// ==================================================
// CSV logging
// ==================================================

// 5 Hz is plenty for TPMS values, while still giving RaceChrono merging
// a fine-grained common time base.
constexpr uint32_t LOG_SAMPLE_INTERVAL_MS = 200;
constexpr uint32_t LOG_FLUSH_INTERVAL_MS  = 1000;
