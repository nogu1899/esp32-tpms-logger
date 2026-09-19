#include <Arduino.h>
#include <Wire.h>
#include <time.h>

#include <Arduino_GFX_Library.h>
#include <lvgl.h>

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

// 物理LCD
#define LCD_PHYS_WIDTH   320
#define LCD_PHYS_HEIGHT  480

// 横画面として使用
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
// Devices
// ==================================================

TCA9554 TCA(0x20);

TouchDrvFT6X36 touch;

SensorPCF85063 rtc;


// ==================================================
// RTC state
// ==================================================

bool rtcReady = false;

uint32_t lastRtcUpdate = 0;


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

static uint16_t draw_buf[SCREEN_WIDTH * 40];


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

    if (touch.getPoint(x, y, 1)) {

        int16_t raw_x = x[0];
        int16_t raw_y = y[0];

        // 320x480 -> 480x320
        int16_t screen_x = raw_y;
        int16_t screen_y =
            (LCD_PHYS_WIDTH - 1) - raw_x;

        if (screen_x < 0)
            screen_x = 0;

        if (screen_x >= SCREEN_WIDTH)
            screen_x = SCREEN_WIDTH - 1;

        if (screen_y < 0)
            screen_y = 0;

        if (screen_y >= SCREEN_HEIGHT)
            screen_y = SCREEN_HEIGHT - 1;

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
// SquareLine Button Test
// ==================================================

void sync_button_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "Touch OK!"
        );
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

    rtc.getDateTime(&timeinfo);

    char dateTimeText[32];

    snprintf(
        dateTimeText,
        sizeof(dateTimeText),
        "%04d/%02d/%02d\n%02d:%02d:%02d",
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
// setup
// ==================================================

void setup()
{
    // --------------------------------------------------
    // I2C
    // --------------------------------------------------

    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );


    // --------------------------------------------------
    // RTC
    // --------------------------------------------------

    rtcReady = rtc.begin(
        Wire,
        I2C_SDA,
        I2C_SCL
    );

    // --------------------------------------------------
    // TCA9554
    // --------------------------------------------------

    TCA.begin();

    TCA.pinMode1(
        1,
        OUTPUT
    );


    // --------------------------------------------------
    // LCD Reset
    // --------------------------------------------------

    lcd_reset();


    // --------------------------------------------------
    // Touch
    // --------------------------------------------------

    touch.begin(
        Wire,
        FT6X36_SLAVE_ADDRESS
    );


    // --------------------------------------------------
    // LCD
    // --------------------------------------------------

    gfx->begin();

    gfx->setRotation(1);

    gfx->fillScreen(
        gfx->color565(0, 0, 0)
    );


    // --------------------------------------------------
    // Backlight
    // --------------------------------------------------

    pinMode(
        GFX_BL,
        OUTPUT
    );

    digitalWrite(
        GFX_BL,
        HIGH
    );


    // ==================================================
    // LVGL
    // ==================================================

    lv_init();


    // --------------------------------------------------
    // Tick
    // --------------------------------------------------

    lv_tick_set_cb(
        []() -> uint32_t {
            return millis();
        }
    );


    // --------------------------------------------------
    // Display
    // --------------------------------------------------

    lv_display_t *display =
        lv_display_create(
            SCREEN_WIDTH,
            SCREEN_HEIGHT
        );

    lv_display_set_color_format(
        display,
        LV_COLOR_FORMAT_RGB565
    );

    lv_display_set_buffers(
        display,
        draw_buf,
        nullptr,
        sizeof(draw_buf),
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );

    lv_display_set_flush_cb(
        display,
        display_flush_cb
    );


    // --------------------------------------------------
    // Touch Input
    // --------------------------------------------------

    lv_indev_t *indev =
        lv_indev_create();

    lv_indev_set_type(
        indev,
        LV_INDEV_TYPE_POINTER
    );

    lv_indev_set_read_cb(
        indev,
        touch_read_cb
    );


    // ==================================================
    // SquareLine
    // ==================================================

    ui_init();


    // --------------------------------------------------
    // RTC状態表示
    // --------------------------------------------------

    if (rtcReady) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "RTC OK"
        );

        updateRtcDisplay();

    } else {

        lv_label_set_text(
            ui_uiLabelStatus,
            "RTC ERROR"
        );

        lv_label_set_text(
            ui_uiLabelTime,
            "--:--:--"
        );
    }


    // --------------------------------------------------
    // Button
    // --------------------------------------------------

    lv_obj_add_event_cb(
        ui_uiButtonSync,
        sync_button_event_cb,
        LV_EVENT_CLICKED,
        nullptr
    );
}


// ==================================================
// loop
// ==================================================

void loop()
{
    lv_timer_handler();


    // --------------------------------------------------
    // RTCを1秒ごとに更新
    // --------------------------------------------------

    if (rtcReady) {

        if (millis() - lastRtcUpdate >= 1000) {

            lastRtcUpdate = millis();

            updateRtcDisplay();
        }
    }


    delay(5);
}