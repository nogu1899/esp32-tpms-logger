#include <Arduino.h>
#include <Wire.h>
#include <time.h>

#include <esp_system.h>
#include <esp_heap_caps.h>

#include <Arduino_GFX_Library.h>
#include <lvgl.h>
#include <NimBLEDevice.h>

#include "TCA9554.h"
#include "TouchDrvFT6X36.hpp"
#include "SensorPCF85063.hpp"

// SquareLine UI
extern "C" {
#include "../shared/ui/ui.h"
}


// ==================================================
// Waveshare ESP32-S3-Touch-LCD-3.5
// ==================================================

#define LCD_PHYS_WIDTH   320
#define LCD_PHYS_HEIGHT  480

#define SCREEN_WIDTH     480
#define SCREEN_HEIGHT    320

#define GFX_BL           6

#define SPI_MISO         2
#define SPI_MOSI         1
#define SPI_SCLK         5

#define LCD_CS          -1
#define LCD_DC           3
#define LCD_RST         -1

#define I2C_SDA          8
#define I2C_SCL          7


// ==================================================
// Boot counter
// ==================================================

RTC_DATA_ATTR uint32_t bootCount = 0;


// ==================================================
// Devices
// ==================================================

TCA9554 TCA(0x20);

TouchDrvFT6X36 touch;

SensorPCF85063 rtc;


// ==================================================
// LCD
// ==================================================

Arduino_DataBus *bus = new Arduino_ESP32SPI(
    LCD_DC,
    LCD_CS,
    SPI_SCLK,
    SPI_MOSI,
    SPI_MISO
);

Arduino_GFX *gfx = new Arduino_ST7796(
    bus,
    LCD_RST,
    0,
    true,
    LCD_PHYS_WIDTH,
    LCD_PHYS_HEIGHT
);


// ==================================================
// LVGL
// ==================================================
//
// ★ 重要
//
// LVGL 9.5 が要求する4バイト境界へ
// C++ alignas() で明示的に配置する。
//
// 480 x 40 x RGB565(2 bytes)
// = 38,400 bytes
//
// ==================================================

alignas(4)
static uint8_t draw_buf[
    SCREEN_WIDTH * 40 * 2
];


// ==================================================
// RTC
// ==================================================

bool rtcReady = false;

uint32_t lastRtcUpdate = 0;


// ==================================================
// Reset reason
// ==================================================

const char *resetReasonText(
    esp_reset_reason_t reason)
{
    switch (reason) {

        case ESP_RST_POWERON:
            return "POWERON";

        case ESP_RST_EXT:
            return "EXTERNAL";

        case ESP_RST_SW:
            return "SOFTWARE";

        case ESP_RST_PANIC:
            return "PANIC";

        case ESP_RST_INT_WDT:
            return "INT_WDT";

        case ESP_RST_TASK_WDT:
            return "TASK_WDT";

        case ESP_RST_WDT:
            return "WDT";

        case ESP_RST_DEEPSLEEP:
            return "DEEPSLEEP";

        case ESP_RST_BROWNOUT:
            return "BROWNOUT";

        default:
            return "OTHER";
    }
}


// ==================================================
// LCD Reset
// ==================================================

void lcd_reset()
{
    TCA.write1(1, 1);
    delay(10);

    TCA.write1(1, 0);
    delay(10);

    TCA.write1(1, 1);
    delay(200);
}


// ==================================================
// Diagnostic display
// ==================================================

void drawLine(
    int y,
    const char *text)
{
    gfx->setCursor(
        10,
        y
    );

    gfx->setTextColor(
        gfx->color565(
            255,
            255,
            255
        )
    );

    gfx->setTextSize(2);

    gfx->println(text);
}


void clearDiagnosticScreen()
{
    gfx->fillScreen(
        gfx->color565(
            0,
            0,
            0
        )
    );
}


// ==================================================
// Checkpoint
// ==================================================

void checkpoint(
    int y,
    const char *text)
{
    char buf[128];

    uint32_t freeHeap =
        ESP.getFreeHeap();

    uint32_t largestBlock =
        heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL |
            MALLOC_CAP_8BIT
        );

    snprintf(
        buf,
        sizeof(buf),
        "%s H:%u L:%u",
        text,
        (unsigned int)freeHeap,
        (unsigned int)largestBlock
    );

    drawLine(
        y,
        buf
    );

    delay(800);
}


// ==================================================
// LVGL -> Arduino_GFX
// ==================================================

void display_flush_cb(
    lv_display_t *disp,
    const lv_area_t *area,
    uint8_t *px_map)
{
    int32_t width =
        area->x2 - area->x1 + 1;

    int32_t height =
        area->y2 - area->y1 + 1;

    gfx->draw16bitRGBBitmap(
        area->x1,
        area->y1,
        reinterpret_cast<uint16_t *>(px_map),
        width,
        height
    );

    lv_display_flush_ready(disp);
}


// ==================================================
// Touch -> LVGL
// ==================================================

void touch_read_cb(
    lv_indev_t *indev,
    lv_indev_data_t *data)
{
    int16_t x[1];
    int16_t y[1];

    if (touch.getPoint(
            x,
            y,
            1)) {

        int16_t raw_x =
            x[0];

        int16_t raw_y =
            y[0];

        // 物理 320x480
        //     ↓ 90度回転
        // LVGL 480x320

        int16_t screen_x =
            raw_y;

        int16_t screen_y =
            (LCD_PHYS_WIDTH - 1)
            - raw_x;


        if (screen_x < 0) {
            screen_x = 0;
        }

        if (screen_x >= SCREEN_WIDTH) {
            screen_x =
                SCREEN_WIDTH - 1;
        }

        if (screen_y < 0) {
            screen_y = 0;
        }

        if (screen_y >= SCREEN_HEIGHT) {
            screen_y =
                SCREEN_HEIGHT - 1;
        }


        data->state =
            LV_INDEV_STATE_PRESSED;

        data->point.x =
            screen_x;

        data->point.y =
            screen_y;

    } else {

        data->state =
            LV_INDEV_STATE_RELEASED;
    }
}


// ==================================================
// RTC -> SquareLine
// ==================================================

void updateRtcDisplay()
{
    if (!rtcReady) {
        return;
    }

    struct tm timeinfo;

    rtc.getDateTime(
        &timeinfo
    );

    char dateTimeText[32];

    snprintf(
        dateTimeText,
        sizeof(dateTimeText),

        "%04d/%02d/%02d\n"
        "%02d:%02d:%02d",

        timeinfo.tm_year + 1900,
        timeinfo.tm_mon + 1,
        timeinfo.tm_mday,

        timeinfo.tm_hour,
        timeinfo.tm_min,
        timeinfo.tm_sec
    );

    lv_label_set_text(
        ui_uiLabelTime,
        dateTimeText
    );
}


// ==================================================
// SYNC Button
// ==================================================

void sync_button_event_cb(
    lv_event_t *e)
{
    if (lv_event_get_code(e) ==
        LV_EVENT_CLICKED) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "Touch OK!"
        );
    }
}


// ==================================================
// setup
// ==================================================

void setup()
{
    bootCount++;


    // ==================================================
    // I2C
    // ==================================================

    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );


    // ==================================================
    // TCA9554
    // ==================================================

    TCA.begin();

    TCA.pinMode1(
        1,
        OUTPUT
    );


    // ==================================================
    // LCD
    // ==================================================

    lcd_reset();

    gfx->begin();

    gfx->setRotation(1);

    clearDiagnosticScreen();

    pinMode(
        GFX_BL,
        OUTPUT
    );

    digitalWrite(
        GFX_BL,
        HIGH
    );


    // ==================================================
    // Boot info
    // ==================================================

    char buf[64];

    snprintf(
        buf,
        sizeof(buf),
        "Boot #%lu",
        (unsigned long)bootCount
    );

    drawLine(
        10,
        buf
    );


    esp_reset_reason_t reason =
        esp_reset_reason();

    snprintf(
        buf,
        sizeof(buf),
        "Reset: %s (%d)",
        resetReasonText(reason),
        (int)reason
    );

    drawLine(
        35,
        buf
    );


    checkpoint(
        65,
        "1 LCD OK"
    );


    // ==================================================
    // NimBLE
    // ==================================================

    checkpoint(
        90,
        "2 BLE before"
    );


    NimBLEDevice::init("");


    checkpoint(
        115,
        "3 BLE after"
    );


    // ==================================================
    // RTC
    // ==================================================

    checkpoint(
        140,
        "4 RTC before"
    );


    rtcReady = rtc.begin(
        Wire,
        I2C_SDA,
        I2C_SCL
    );


    if (rtcReady) {

        checkpoint(
            165,
            "5 RTC OK"
        );

    } else {

        checkpoint(
            165,
            "5 RTC ERROR"
        );
    }


    // ==================================================
    // Touch
    // ==================================================

    checkpoint(
        190,
        "6 Touch before"
    );


    touch.begin(
        Wire,
        FT6X36_SLAVE_ADDRESS
    );


    checkpoint(
        215,
        "7 Touch OK"
    );


    // ==================================================
    // LVGL
    // ==================================================

    checkpoint(
        240,
        "8A lv_init before"
    );


    lv_init();


    checkpoint(
        265,
        "8B lv_init OK"
    );


    lv_tick_set_cb(
        []() -> uint32_t {
            return millis();
        }
    );


    checkpoint(
        290,
        "8C tick OK"
    );


    lv_display_t *display =
        lv_display_create(
            SCREEN_WIDTH,
            SCREEN_HEIGHT
        );


    if (display == nullptr) {

        clearDiagnosticScreen();

        checkpoint(
            30,
            "ERR display NULL"
        );

        while (true) {
            delay(1000);
        }
    }


    // ==================================================
    // Phase 2
    // ==================================================

    delay(1000);

    clearDiagnosticScreen();


    checkpoint(
        20,
        "8D display OK"
    );


    // ==================================================
    // Color format
    // ==================================================

    lv_display_set_color_format(
        display,
        LV_COLOR_FORMAT_RGB565
    );


    checkpoint(
        50,
        "8E color OK"
    );


    // ==================================================
    // Draw buffer alignment check
    // ==================================================

    char alignText[80];

    snprintf(
        alignText,
        sizeof(alignText),
        "BUF addr mod 4 = %u",
        (unsigned int)(
            (uintptr_t)draw_buf % 4
        )
    );

    drawLine(
        75,
        alignText
    );

    delay(1200);


    // ==================================================
    // Display buffers
    // ==================================================

    lv_display_set_buffers(
        display,
        draw_buf,
        nullptr,
        sizeof(draw_buf),
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );


    checkpoint(
        105,
        "8F buffers OK"
    );


    // ==================================================
    // Flush callback
    // ==================================================

    lv_display_set_flush_cb(
        display,
        display_flush_cb
    );


    checkpoint(
        135,
        "8G flush OK"
    );


    // ==================================================
    // Input device
    // ==================================================

    lv_indev_t *indev =
        lv_indev_create();


    if (indev == nullptr) {

        checkpoint(
            165,
            "ERR indev NULL"
        );

        while (true) {
            delay(1000);
        }
    }


    checkpoint(
        165,
        "8H indev OK"
    );


    lv_indev_set_type(
        indev,
        LV_INDEV_TYPE_POINTER
    );


    checkpoint(
        195,
        "8I type OK"
    );


    lv_indev_set_read_cb(
        indev,
        touch_read_cb
    );


    checkpoint(
        225,
        "8J read CB OK"
    );


    // ==================================================
    // SquareLine
    // ==================================================

    checkpoint(
        255,
        "9A UI before"
    );


    ui_init();


    // ==================================================
    // UI
    // ==================================================

    lv_label_set_text(
        ui_uiLabelStatus,
        "UI initialized"
    );


    if (rtcReady) {

        updateRtcDisplay();

    } else {

        lv_label_set_text(
            ui_uiLabelTime,
            "--/--/--\n--:--:--"
        );
    }


    lv_obj_add_event_cb(
        ui_uiButtonSync,
        sync_button_event_cb,
        LV_EVENT_CLICKED,
        nullptr
    );


    // ==================================================
    // First render
    // ==================================================

    for (int i = 0; i < 20; i++) {

        lv_timer_handler();

        delay(10);
    }


    lv_label_set_text(
        ui_uiLabelStatus,
        "UI OK"
    );
}


// ==================================================
// loop
// ==================================================

void loop()
{
    lv_timer_handler();


    if (rtcReady) {

        if (millis() - lastRtcUpdate >= 1000) {

            lastRtcUpdate =
                millis();

            updateRtcDisplay();
        }
    }


    delay(5);
}