#include "display.h"

#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include <lvgl.h>

#include "TCA9554.h"
#include "TouchDrvFT6X36.hpp"

#include "app_config.h"
#include "tpms_config.h"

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

bool settingsSaveRequested = false;

TpmsAssignments currentAssignments = {
    { TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF }
};

TpmsAssignments workingAssignments = {
    { TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF }
};

TpmsAssignments pendingAssignments = {
    { TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF }
};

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

const char *sensorAssignmentText(uint8_t sensorIndex)
{
    if (sensorIndex == TPMS_SENSOR_OFF || sensorIndex >= TPMS_SENSOR_COUNT) {
        return "OFF";
    }
    return TPMS_SENSOR_IDS[sensorIndex];
}

lv_obj_t *settingsValueLabel(uint8_t wheelIndex)
{
    switch (wheelIndex) {
        case TPMS_WHEEL_FL: return ui_uiLabelSettingsFLValue;
        case TPMS_WHEEL_FR: return ui_uiLabelSettingsFRValue;
        case TPMS_WHEEL_RL: return ui_uiLabelSettingsRLValue;
        case TPMS_WHEEL_RR: return ui_uiLabelSettingsRRValue;
        default: return nullptr;
    }
}

void refreshSettingsScreen()
{
    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        lv_obj_t *label = settingsValueLabel(wheel);
        if (label == nullptr) continue;

        lv_label_set_text(
            label,
            sensorAssignmentText(workingAssignments.sensorForWheel[wheel])
        );
    }
}

bool sensorUsedByOtherWheel(uint8_t wheelIndex, uint8_t sensorIndex)
{
    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        if (wheel == wheelIndex) continue;
        if (workingAssignments.sensorForWheel[wheel] == sensorIndex) return true;
    }
    return false;
}

void cycleWheelAssignment(uint8_t wheelIndex)
{
    if (wheelIndex >= TPMS_WHEEL_COUNT) return;

    const uint8_t current = workingAssignments.sensorForWheel[wheelIndex];
    uint8_t position = (current == TPMS_SENSOR_OFF) ? TPMS_SENSOR_COUNT : current;

    for (uint8_t attempt = 0; attempt < TPMS_SENSOR_COUNT + 1; ++attempt) {
        position = (position + 1) % (TPMS_SENSOR_COUNT + 1);
        const uint8_t candidate =
            (position == TPMS_SENSOR_COUNT) ? TPMS_SENSOR_OFF : position;

        if (candidate == TPMS_SENSOR_OFF ||
            !sensorUsedByOtherWheel(wheelIndex, candidate)) {
            workingAssignments.sensorForWheel[wheelIndex] = candidate;
            break;
        }
    }

    refreshSettingsScreen();
}

void syncButtonEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        syncRequested = true;
    }
}

void settingsButtonEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;

    workingAssignments = currentAssignments;
    refreshSettingsScreen();
    lv_screen_load(ui_Settings);
}

void settingsWheelEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;

    const uintptr_t wheelIndex = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    cycleWheelAssignment(static_cast<uint8_t>(wheelIndex));
}

void settingsBackEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        lv_screen_load(ui_Screen1);
    }
}

void settingsSaveEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;

    pendingAssignments = workingAssignments;
    settingsSaveRequested = true;
    lv_screen_load(ui_Screen1);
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

    lv_obj_add_event_cb(
        ui_uiButtonSettings,
        settingsButtonEventCb,
        LV_EVENT_CLICKED,
        nullptr
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsFL,
        settingsWheelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(static_cast<uintptr_t>(TPMS_WHEEL_FL))
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsFR,
        settingsWheelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(static_cast<uintptr_t>(TPMS_WHEEL_FR))
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsRL,
        settingsWheelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(static_cast<uintptr_t>(TPMS_WHEEL_RL))
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsRR,
        settingsWheelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(static_cast<uintptr_t>(TPMS_WHEEL_RR))
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsBack,
        settingsBackEventCb,
        LV_EVENT_CLICKED,
        nullptr
    );

    lv_obj_add_event_cb(
        ui_uiButtonSettingsSave,
        settingsSaveEventCb,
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


void displaySetTpmsAssignments(const TpmsAssignments &assignments)
{
    currentAssignments = assignments;

    static const char *const wheelNames[TPMS_WHEEL_COUNT] = {
        "FL", "FR", "RL", "RR"
    };

    lv_obj_t *nameLabels[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLName, ui_uiLabelFRName, ui_uiLabelRLName, ui_uiLabelRRName
    };

    lv_obj_t *pressureLabels[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLPressure, ui_uiLabelFRPressure,
        ui_uiLabelRLPressure, ui_uiLabelRRPressure
    };

    lv_obj_t *temperatureLabels[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLTemp, ui_uiLabelFRTemp,
        ui_uiLabelRLTemp, ui_uiLabelRRTemp
    };

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        if (nameLabels[wheel] != nullptr) {
            lv_label_set_text(nameLabels[wheel], wheelNames[wheel]);
        }

        const bool enabled =
            assignments.sensorForWheel[wheel] != TPMS_SENSOR_OFF;

        if (pressureLabels[wheel] != nullptr) {
            lv_label_set_text(
                pressureLabels[wheel],
                enabled ? "--.-- bar" : "OFF"
            );
        }

        if (temperatureLabels[wheel] != nullptr) {
            lv_label_set_text(
                temperatureLabels[wheel],
                enabled ? "--.- °C" : ""
            );
        }
    }
}

void displaySetTpmsReading(
    uint8_t wheelIndex,
    float pressureBar,
    float temperatureC)
{
    lv_obj_t *pressureLabel = nullptr;
    lv_obj_t *temperatureLabel = nullptr;

    switch (wheelIndex) {
        case TPMS_WHEEL_FL:
            pressureLabel = ui_uiLabelFLPressure;
            temperatureLabel = ui_uiLabelFLTemp;
            break;
        case TPMS_WHEEL_FR:
            pressureLabel = ui_uiLabelFRPressure;
            temperatureLabel = ui_uiLabelFRTemp;
            break;
        case TPMS_WHEEL_RL:
            pressureLabel = ui_uiLabelRLPressure;
            temperatureLabel = ui_uiLabelRLTemp;
            break;
        case TPMS_WHEEL_RR:
            pressureLabel = ui_uiLabelRRPressure;
            temperatureLabel = ui_uiLabelRRTemp;
            break;
        default:
            return;
    }

    if (pressureLabel != nullptr) {
        char pressureText[24];
        snprintf(pressureText, sizeof(pressureText), "%.2f bar", pressureBar);
        lv_label_set_text(pressureLabel, pressureText);
    }

    if (temperatureLabel != nullptr) {
        char temperatureText[24];
        snprintf(temperatureText, sizeof(temperatureText), "%.1f °C", temperatureC);
        lv_label_set_text(temperatureLabel, temperatureText);
    }
}

bool displayConsumeTpmsSettingsSave(TpmsAssignments &assignments)
{
    if (!settingsSaveRequested) return false;

    settingsSaveRequested = false;
    assignments = pendingAssignments;
    return true;
}

bool displayConsumeSyncRequest()
{
    if (!syncRequested) {
        return false;
    }

    syncRequested = false;
    return true;
}
