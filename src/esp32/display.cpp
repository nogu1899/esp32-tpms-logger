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

volatile bool recordButtonRequested = false;

bool tpmsSettingsEnabled = true;

bool settingsSaveRequested = false;

TpmsAssignments currentAssignments = {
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

const char *wheelName(
    uint8_t wheelIndex)
{
    switch (wheelIndex) {

        case TPMS_WHEEL_FL:
            return "FL";

        case TPMS_WHEEL_FR:
            return "FR";

        case TPMS_WHEEL_RL:
            return "RL";

        case TPMS_WHEEL_RR:
            return "RR";

        default:
            return "?";
    }
}


const char *sensorAssignmentText(
    uint8_t sensorIndex)
{
    if (sensorIndex ==
        TPMS_SENSOR_OFF) {

        return "OFF";
    }

    if (sensorIndex >=
        TPMS_SENSOR_COUNT) {

        return "OFF";
    }

    return TPMS_SENSOR_IDS[
        sensorIndex
    ];
}


int8_t wheelUsingSensor(
    uint8_t sensorIndex,
    uint8_t exceptWheel)
{
    for (uint8_t wheel = 0;
         wheel < TPMS_WHEEL_COUNT;
         ++wheel) {

        if (wheel ==
            exceptWheel) {

            continue;
        }

        if (currentAssignments
                .sensorForWheel[wheel] ==
            sensorIndex) {

            return static_cast<int8_t>(
                wheel
            );
        }
    }

    return -1;
}


lv_obj_t *assignButton(
    uint8_t sensorIndex)
{
    switch (sensorIndex) {

        case 0:
            return ui_uiButtonAssign0;

        case 1:
            return ui_uiButtonAssign1;

        case 2:
            return ui_uiButtonAssign2;

        case 3:
            return ui_uiButtonAssign3;

        default:
            return nullptr;
    }
}


lv_obj_t *assignLabel(
    uint8_t sensorIndex)
{
    switch (sensorIndex) {

        case 0:
            return ui_uiLabelAssign0;

        case 1:
            return ui_uiLabelAssign1;

        case 2:
            return ui_uiLabelAssign2;

        case 3:
            return ui_uiLabelAssign3;

        default:
            return nullptr;
    }
}


uint8_t selectedWheel =
    TPMS_WHEEL_FL;


void refreshAssignScreen()
{
    char title[32];

    snprintf(
        title,
        sizeof(title),
        "%s SENSOR",
        wheelName(
            selectedWheel
        )
    );

    lv_label_set_text(
        ui_uiLabelAssignTitle,
        title
    );


    char hint[64];

    snprintf(
        hint,
        sizeof(hint),
        "Current: %s",
        sensorAssignmentText(
            currentAssignments
                .sensorForWheel[
                    selectedWheel
                ]
        )
    );

    lv_label_set_text(
        ui_uiLabelAssignHint,
        hint
    );


    // OFF is always selectable.
    lv_obj_clear_state(
        ui_uiButtonAssignOff,
        LV_STATE_DISABLED
    );


    for (uint8_t sensor = 0;
         sensor < TPMS_SENSOR_COUNT;
         ++sensor) {

        lv_obj_t *button =
            assignButton(
                sensor
            );

        lv_obj_t *label =
            assignLabel(
                sensor
            );

        if (button == nullptr ||
            label == nullptr) {

            continue;
        }


        const int8_t usedBy =
            wheelUsingSensor(
                sensor,
                selectedWheel
            );


        char text[32];

        if (usedBy >= 0) {

            snprintf(
                text,
                sizeof(text),
                "%s [%s]",
                TPMS_SENSOR_IDS[sensor],
                wheelName(
                    static_cast<uint8_t>(
                        usedBy
                    )
                )
            );

            lv_obj_add_state(
                button,
                LV_STATE_DISABLED
            );

        } else {

            const bool current =
                currentAssignments
                    .sensorForWheel[
                        selectedWheel
                    ] == sensor;

            snprintf(
                text,
                sizeof(text),
                current
                    ? "%s *"
                    : "%s",
                TPMS_SENSOR_IDS[sensor]
            );

            lv_obj_clear_state(
                button,
                LV_STATE_DISABLED
            );
        }

        lv_label_set_text(
            label,
            text
        );
    }
}


void recordButtonEventCb(
    lv_event_t *event)
{
    if (lv_event_get_code(event) ==
        LV_EVENT_CLICKED) {

        recordButtonRequested =
            true;
    }
}


void wheelLabelEventCb(
    lv_event_t *event)
{
    if (lv_event_get_code(event) !=
        LV_EVENT_CLICKED ||
        !tpmsSettingsEnabled) {

        return;
    }

    const uintptr_t wheelIndex =
        reinterpret_cast<uintptr_t>(
            lv_event_get_user_data(
                event
            )
        );

    if (wheelIndex >=
        TPMS_WHEEL_COUNT) {

        return;
    }

    selectedWheel =
        static_cast<uint8_t>(
            wheelIndex
        );

    refreshAssignScreen();

    lv_screen_load(
        ui_Settings
    );
}


void assignSensorEventCb(
    lv_event_t *event)
{
    if (lv_event_get_code(event) !=
        LV_EVENT_CLICKED) {

        return;
    }

    const uintptr_t rawSensor =
        reinterpret_cast<uintptr_t>(
            lv_event_get_user_data(
                event
            )
        );

    const uint8_t sensor =
        static_cast<uint8_t>(
            rawSensor
        );


    if (sensor !=
        TPMS_SENSOR_OFF) {

        if (sensor >=
            TPMS_SENSOR_COUNT) {

            return;
        }

        if (wheelUsingSensor(
                sensor,
                selectedWheel
            ) >= 0) {

            // Should not normally occur because used buttons
            // are disabled, but keep a safety check.
            lv_label_set_text(
                ui_uiLabelAssignHint,
                "Sensor already assigned"
            );

            return;
        }
    }


    pendingAssignments =
        currentAssignments;

    pendingAssignments
        .sensorForWheel[
            selectedWheel
        ] =
        sensor;

    settingsSaveRequested =
        true;

    lv_screen_load(
        ui_Screen1
    );
}


void assignBackEventCb(
    lv_event_t *event)
{
    if (lv_event_get_code(event) ==
        LV_EVENT_CLICKED) {

        lv_screen_load(
            ui_Screen1
        );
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
        recordButtonEventCb,
        LV_EVENT_CLICKED,
        nullptr
    );

    // FL / FR / RL / RR labels are the settings entry points.
    lv_obj_add_flag(
        ui_uiLabelFLName,
        LV_OBJ_FLAG_CLICKABLE
    );

    lv_obj_add_flag(
        ui_uiLabelFRName,
        LV_OBJ_FLAG_CLICKABLE
    );

    lv_obj_add_flag(
        ui_uiLabelRLName,
        LV_OBJ_FLAG_CLICKABLE
    );

    lv_obj_add_flag(
        ui_uiLabelRRName,
        LV_OBJ_FLAG_CLICKABLE
    );

    lv_obj_add_event_cb(
        ui_uiLabelFLName,
        wheelLabelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(
                TPMS_WHEEL_FL
            )
        )
    );

    lv_obj_add_event_cb(
        ui_uiLabelFRName,
        wheelLabelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(
                TPMS_WHEEL_FR
            )
        )
    );

    lv_obj_add_event_cb(
        ui_uiLabelRLName,
        wheelLabelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(
                TPMS_WHEEL_RL
            )
        )
    );

    lv_obj_add_event_cb(
        ui_uiLabelRRName,
        wheelLabelEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(
                TPMS_WHEEL_RR
            )
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssignOff,
        assignSensorEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(
                TPMS_SENSOR_OFF
            )
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssign0,
        assignSensorEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(0)
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssign1,
        assignSensorEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(1)
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssign2,
        assignSensorEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(2)
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssign3,
        assignSensorEventCb,
        LV_EVENT_CLICKED,
        reinterpret_cast<void *>(
            static_cast<uintptr_t>(3)
        )
    );

    lv_obj_add_event_cb(
        ui_uiButtonAssignBack,
        assignBackEventCb,
        LV_EVENT_CLICKED,
        nullptr
    );

    displaySetRecordButtonState(
        DisplayRecordButtonState::Start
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
        "FL >", "FR >", "RL >", "RR >"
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

void displaySetTpmsSettingsEnabled(
    bool enabled)
{
    tpmsSettingsEnabled =
        enabled;
}

void displaySetRecordButtonState(
    DisplayRecordButtonState state)
{
    if (ui_uiButtonSync == nullptr ||
        ui_uiLabelSyncButton == nullptr) {

        return;
    }

    const char *text =
        "START";

    bool enabled = true;

    switch (state) {

        case DisplayRecordButtonState::Start:
            text = "START";
            enabled = true;
            break;

        case DisplayRecordButtonState::Syncing:
            text = "SYNC...";
            enabled = false;
            break;

        case DisplayRecordButtonState::Stop:
            text = "STOP";
            enabled = true;
            break;
    }

    lv_label_set_text(
        ui_uiLabelSyncButton,
        text
    );

    if (enabled) {
        lv_obj_clear_state(
            ui_uiButtonSync,
            LV_STATE_DISABLED
        );
    } else {
        lv_obj_add_state(
            ui_uiButtonSync,
            LV_STATE_DISABLED
        );
    }
}

bool displayConsumeRecordButtonRequest()
{
    if (!recordButtonRequested) {
        return false;
    }

    recordButtonRequested = false;
    return true;
}
