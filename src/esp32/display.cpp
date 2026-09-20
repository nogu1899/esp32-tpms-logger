#include "display.h"

#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include <lvgl.h>

#include "TCA9554.h"
#include "TouchDrvFT6X36.hpp"

#include "app_config.h"

extern "C" {
#include "../shared/ui/ui.h"
}

namespace {

TCA9554 tca(0x20);
TouchDrvFT6X36 touch;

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
// IMPORTANT
//
// NimBLE等を追加してリンク配置が変わっても、
// LVGL描画バッファが必ず要求境界に配置されるようにする。
// この alignas() は外さない。
// ==================================================

alignas(LV_DRAW_BUF_ALIGN)
static uint8_t drawBuf[
    SCREEN_WIDTH *
    LVGL_DRAW_BUFFER_LINES *
    2
];

volatile bool syncRequested = false;

void lcdReset()
{
    // Waveshare LCD RESET:
    // TCA9554 Port 1
    tca.write1(1, 1);
    delay(10);

    tca.write1(1, 0);
    delay(10);

    tca.write1(1, 1);
    delay(200);
}

void displayFlushCb(
    lv_display_t *disp,
    const lv_area_t *area,
    uint8_t *pxMap)
{
    const int32_t width =
        area->x2 - area->x1 + 1;

    const int32_t height =
        area->y2 - area->y1 + 1;

    gfx->draw16bitRGBBitmap(
        area->x1,
        area->y1,
        reinterpret_cast<uint16_t *>(pxMap),
        width,
        height
    );

    lv_display_flush_ready(disp);
}

void touchReadCb(
    lv_indev_t *indev,
    lv_indev_data_t *data)
{
    (void)indev;

    int16_t x[1];
    int16_t y[1];

    if (!touch.getPoint(x, y, 1)) {
        data->state =
            LV_INDEV_STATE_RELEASED;
        return;
    }

    const int16_t rawX = x[0];
    const int16_t rawY = y[0];

    // Physical 320x480 -> landscape 480x320
    int16_t screenX =
        rawY;

    int16_t screenY =
        (LCD_PHYS_WIDTH - 1) - rawX;

    if (screenX < 0) {
        screenX = 0;
    }
    if (screenX >= SCREEN_WIDTH) {
        screenX = SCREEN_WIDTH - 1;
    }

    if (screenY < 0) {
        screenY = 0;
    }
    if (screenY >= SCREEN_HEIGHT) {
        screenY = SCREEN_HEIGHT - 1;
    }

    data->state =
        LV_INDEV_STATE_PRESSED;

    data->point.x =
        screenX;

    data->point.y =
        screenY;
}

void syncButtonEventCb(
    lv_event_t *event)
{
    if (lv_event_get_code(event) ==
        LV_EVENT_CLICKED) {

        syncRequested = true;
    }
}

} // namespace

bool displayBegin()
{
    // Wire.begin() は main.cpp で実行済み

    tca.begin();
    tca.pinMode1(1, OUTPUT);

    lcdReset();

    touch.begin(
        Wire,
        FT6X36_SLAVE_ADDRESS
    );

    gfx->begin();
    gfx->setRotation(1);

    gfx->fillScreen(
        gfx->color565(0, 0, 0)
    );

    pinMode(
        GFX_BL,
        OUTPUT
    );

    digitalWrite(
        GFX_BL,
        HIGH
    );

    lv_init();

    lv_tick_set_cb(
        []() -> uint32_t {
            return millis();
        }
    );

    lv_display_t *display =
        lv_display_create(
            SCREEN_WIDTH,
            SCREEN_HEIGHT
        );

    if (display == nullptr) {
        return false;
    }

    lv_display_set_color_format(
        display,
        LV_COLOR_FORMAT_RGB565
    );

    lv_display_set_buffers(
        display,
        drawBuf,
        nullptr,
        sizeof(drawBuf),
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );

    lv_display_set_flush_cb(
        display,
        displayFlushCb
    );

    lv_indev_t *indev =
        lv_indev_create();

    if (indev == nullptr) {
        return false;
    }

    lv_indev_set_type(
        indev,
        LV_INDEV_TYPE_POINTER
    );

    lv_indev_set_read_cb(
        indev,
        touchReadCb
    );

    ui_init();

    lv_obj_add_event_cb(
        ui_uiButtonSync,
        syncButtonEventCb,
        LV_EVENT_CLICKED,
        nullptr
    );

    return true;
}

void displayLoop()
{
    lv_timer_handler();
}

void displaySetStatus(
    const char *text)
{
    if (ui_uiLabelStatus != nullptr) {
        lv_label_set_text(
            ui_uiLabelStatus,
            text
        );
    }
}

void displaySetDateTime(
    const std::tm &timeInfo)
{
    if (ui_uiLabelTime == nullptr) {
        return;
    }

    char text[32];

    snprintf(
        text,
        sizeof(text),
        "%04d/%02d/%02d\n"
        "%02d:%02d:%02d",
        timeInfo.tm_year + 1900,
        timeInfo.tm_mon + 1,
        timeInfo.tm_mday,
        timeInfo.tm_hour,
        timeInfo.tm_min,
        timeInfo.tm_sec
    );

    lv_label_set_text(
        ui_uiLabelTime,
        text
    );
}


void displaySetTpmsReading(
    uint8_t sensorIndex,
    const char *sensorId,
    float pressureBar,
    float temperatureC)
{
    lv_obj_t *nameLabel =
        nullptr;

    lv_obj_t *pressureLabel =
        nullptr;

    lv_obj_t *temperatureLabel =
        nullptr;

    switch (sensorIndex) {

        case 0:
            nameLabel =
                ui_uiLabelFLName;

            pressureLabel =
                ui_uiLabelFLPressure;

            temperatureLabel =
                ui_uiLabelFLTemp;
            break;

        case 1:
            nameLabel =
                ui_uiLabelFRName;

            pressureLabel =
                ui_uiLabelFRPressure;

            temperatureLabel =
                ui_uiLabelFRTemp;
            break;

        case 2:
            nameLabel =
                ui_uiLabelRLName;

            pressureLabel =
                ui_uiLabelRLPressure;

            temperatureLabel =
                ui_uiLabelRLTemp;
            break;

        case 3:
            nameLabel =
                ui_uiLabelRRName;

            pressureLabel =
                ui_uiLabelRRPressure;

            temperatureLabel =
                ui_uiLabelRRTemp;
            break;

        default:
            return;
    }


    // まだ車輪位置を決めていないので、
    // FL/FR/RL/RRの代わりにセンサーIDを表示する。
    if (nameLabel != nullptr &&
        sensorId != nullptr) {

        lv_label_set_text(
            nameLabel,
            sensorId
        );
    }


    if (pressureLabel != nullptr) {

        char pressureText[24];

        snprintf(
            pressureText,
            sizeof(pressureText),
            "%.2f bar",
            pressureBar
        );

        lv_label_set_text(
            pressureLabel,
            pressureText
        );
    }


    if (temperatureLabel != nullptr) {

        char temperatureText[24];

        snprintf(
            temperatureText,
            sizeof(temperatureText),
            "%.1f \xC2\xB0" "C",
            temperatureC
        );

        lv_label_set_text(
            temperatureLabel,
            temperatureText
        );
    }
}


bool displayConsumeSyncRequest()
{
    if (!syncRequested) {
        return false;
    }

    syncRequested = false;
    return true;
}
