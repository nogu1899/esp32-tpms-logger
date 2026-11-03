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



lv_obj_t *debugLogButton = nullptr;
lv_obj_t *debugLogLabel = nullptr;
bool debugLogToggleRequested = false;
int displayedDebugLogState = -1;

void debugLogEventCb(lv_event_t *event)
{
    // UI callback only queues a request; all SD/NVS work happens in main loop.
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) debugLogToggleRequested = true;
}

bool createDebugLogButton()
{
    // Free header space between the title and date; do not crowd the bottom controls.
    debugLogButton = lv_button_create(ui_Screen1);
    if (debugLogButton == nullptr) return false;
    debugLogLabel = lv_label_create(debugLogButton);
    if (debugLogLabel == nullptr) return false;
    lv_obj_set_pos(debugLogButton, 178, 4);
    lv_obj_set_size(debugLogButton, 124, 38);
    lv_obj_remove_flag(debugLogButton, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(debugLogButton, 8, 0);
    lv_obj_set_style_border_width(debugLogButton, 2, 0);
    lv_obj_set_style_border_color(debugLogButton, lv_color_hex(0x101010), 0);
    lv_obj_set_style_shadow_width(debugLogButton, 0, 0);
    lv_obj_set_style_pad_all(debugLogButton, 0, 0);
    lv_obj_set_style_text_font(debugLogLabel, &lv_font_montserrat_14, 0);
    lv_label_set_text_static(debugLogLabel, "DEBUG...");
    lv_obj_center(debugLogLabel);
    lv_obj_add_event_cb(debugLogButton, debugLogEventCb, LV_EVENT_CLICKED, nullptr);
    return true;
}

constexpr uint32_t BACKLIGHT_PWM_HZ = 5000;
constexpr uint8_t BACKLIGHT_PWM_BITS = 8;
constexpr uint8_t BRIGHTNESS_LEVELS[] = {100, 75, 50, 25};
uint8_t brightnessIndex = 0;
bool backlightPwmReady = false;
lv_obj_t *brightnessButton = nullptr;
lv_obj_t *brightnessLabel = nullptr;
lv_obj_t *elapsedLabel = nullptr;
char brightnessText[20] = "LIGHT 100%";
char elapsedText[24] = "TIME 00:00";

bool recordingClockRunning = false;
uint32_t recordingClockStartedAt = 0;
uint32_t recordingElapsedSeconds = 0;
uint32_t displayedElapsedSeconds = UINT32_MAX;

void updateElapsedLabel(bool force = false)
{
    if (elapsedLabel == nullptr) return;
    if (recordingClockRunning) {
        recordingElapsedSeconds = (millis() - recordingClockStartedAt) / 1000U;
    }
    if (!force && displayedElapsedSeconds == recordingElapsedSeconds) return;

    displayedElapsedSeconds = recordingElapsedSeconds;
    snprintf(elapsedText, sizeof(elapsedText), "%s %02lu:%02lu",
             recordingClockRunning ? "REC" : "TIME",
             static_cast<unsigned long>(recordingElapsedSeconds / 60U),
             static_cast<unsigned long>(recordingElapsedSeconds % 60U));
    // Persistent buffer: updating the clock does not allocate a new label string.
    lv_label_set_text_static(elapsedLabel, elapsedText);
}

void brightnessEventCb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED || !backlightPwmReady) return;
    const uint8_t nextIndex = (brightnessIndex + 1U) %
        (sizeof(BRIGHTNESS_LEVELS) / sizeof(BRIGHTNESS_LEVELS[0]));
    const uint32_t duty = (255U * BRIGHTNESS_LEVELS[nextIndex] + 50U) / 100U;
    if (!ledcWrite(GFX_BL, duty)) {
        Serial.println("[DISPLAY] backlight PWM update failed");
        return;
    }
    brightnessIndex = nextIndex;
    snprintf(brightnessText, sizeof(brightnessText), "LIGHT %u%%",
             static_cast<unsigned>(BRIGHTNESS_LEVELS[brightnessIndex]));
    lv_label_set_text_static(brightnessLabel, brightnessText);
}


void applyDaylightColors()
{
    // High-contrast main screen for use in bright surroundings.
    lv_obj_set_style_bg_color(ui_Screen1, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ui_Screen1, LV_OPA_COVER, 0);

    lv_obj_t *panels[TPMS_WHEEL_COUNT] = {
        ui_uiPanelFL, ui_uiPanelFR, ui_uiPanelRL, ui_uiPanelRR
    };
    lv_obj_t *names[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLName, ui_uiLabelFRName, ui_uiLabelRLName, ui_uiLabelRRName
    };
    lv_obj_t *pressures[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLPressure, ui_uiLabelFRPressure,
        ui_uiLabelRLPressure, ui_uiLabelRRPressure
    };
    lv_obj_t *temperatures[TPMS_WHEEL_COUNT] = {
        ui_uiLabelFLTemp, ui_uiLabelFRTemp, ui_uiLabelRLTemp, ui_uiLabelRRTemp
    };
    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        lv_obj_set_style_bg_color(panels[wheel], lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(panels[wheel], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(panels[wheel], lv_color_hex(0x101010), 0);
        lv_obj_set_style_border_width(panels[wheel], 2, 0);
        lv_obj_set_style_shadow_width(panels[wheel], 0, 0);
        lv_obj_set_style_text_color(names[wheel], lv_color_hex(0x003B70), 0);
        lv_obj_set_style_text_color(pressures[wheel], lv_color_hex(0x000000), 0);
        lv_obj_set_style_text_font(pressures[wheel], &lv_font_montserrat_32, 0);
        lv_obj_set_width(pressures[wheel], 190);
        lv_obj_set_x(pressures[wheel], 0);
        lv_obj_set_style_text_color(temperatures[wheel], lv_color_hex(0x101010), 0);
        lv_obj_set_style_text_font(temperatures[wheel], &lv_font_montserrat_16, 0);
    }
    lv_obj_set_style_text_color(ui_uiLabelTitle, lv_color_hex(0x000000), 0);
    lv_obj_set_style_text_color(ui_uiLabelTime, lv_color_hex(0x101010), 0);
    lv_obj_set_style_text_color(ui_uiLabelStatus, lv_color_hex(0x000000), 0);
    lv_obj_set_style_text_font(ui_uiLabelSyncButton, &lv_font_montserrat_16, 0);
}

bool createRecordingFooter()
{
    // Panels end at y=264 on the 480x320 screen; keep all footer controls below them.
    lv_obj_set_align(ui_uiLabelStatus, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(ui_uiLabelStatus, 10, 270);
    lv_obj_set_size(ui_uiLabelStatus, 170, 18);
    lv_label_set_long_mode(ui_uiLabelStatus, LV_LABEL_LONG_MODE_DOTS);

    elapsedLabel = lv_label_create(ui_Screen1);
    brightnessButton = lv_button_create(ui_Screen1);
    if (elapsedLabel == nullptr || brightnessButton == nullptr) return false;
    brightnessLabel = lv_label_create(brightnessButton);
    if (brightnessLabel == nullptr) return false;

    lv_obj_set_pos(elapsedLabel, 10, 291);
    lv_obj_set_size(elapsedLabel, 170, 20);
    lv_obj_set_style_text_font(elapsedLabel, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(elapsedLabel, lv_color_hex(0x000000), 0);
    updateElapsedLabel(true);

    lv_obj_set_pos(brightnessButton, 190, 274);
    lv_obj_set_size(brightnessButton, 145, 40);
    lv_obj_remove_flag(brightnessButton, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(brightnessButton, 10, 0);
    lv_obj_set_style_bg_color(brightnessButton, lv_color_hex(0xFFE066), 0);
    lv_obj_set_style_bg_color(brightnessButton, lv_color_hex(0xF2C94C), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(brightnessButton, 2, 0);
    lv_obj_set_style_border_color(brightnessButton, lv_color_hex(0x101010), 0);
    lv_obj_set_style_shadow_width(brightnessButton, 0, 0);
    lv_obj_set_style_pad_all(brightnessButton, 0, 0);
    lv_obj_set_style_text_font(brightnessLabel, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(brightnessLabel, lv_color_hex(0x000000), 0);
    lv_label_set_text_static(brightnessLabel, brightnessText);
    lv_obj_center(brightnessLabel);
    lv_obj_add_event_cb(brightnessButton, brightnessEventCb, LV_EVENT_CLICKED, nullptr);
    if (!backlightPwmReady) {
        lv_obj_add_state(brightnessButton, LV_STATE_DISABLED);
        lv_label_set_text_static(brightnessLabel, "LIGHT ERROR");
    }

    lv_obj_set_align(ui_uiButtonSync, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(ui_uiButtonSync, 355, 274);
    lv_obj_set_size(ui_uiButtonSync, 120, 40);
    return true;
}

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

    // Preserve the existing 4 px upward touch calibration.
    screenY -= 4;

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

    // Arduino-ESP32 3.x uses pin-based LEDC APIs. Keep the screen lit if PWM fails.
    backlightPwmReady = ledcAttach(GFX_BL, BACKLIGHT_PWM_HZ, BACKLIGHT_PWM_BITS);
    if (backlightPwmReady && !ledcWrite(GFX_BL, 255)) {
        ledcDetach(GFX_BL);
        backlightPwmReady = false;
    }
    if (!backlightPwmReady) {
        pinMode(GFX_BL, OUTPUT);
        digitalWrite(GFX_BL, HIGH);
        Serial.println("[DISPLAY] backlight PWM unavailable; using full brightness");
    }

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
    applyDaylightColors();

    if (!createRecordingFooter() || !createDebugLogButton()) return false;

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
    updateElapsedLabel();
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

    // This state changes to Stop only after CSV recording has actually started.
    // GPS synchronization time is excluded. Keep the final elapsed time after STOP/error.
    if (state == DisplayRecordButtonState::Stop && !recordingClockRunning) {
        recordingClockStartedAt = millis();
        recordingElapsedSeconds = 0;
        displayedElapsedSeconds = UINT32_MAX;
        recordingClockRunning = true;
        updateElapsedLabel(true);
    } else if (state != DisplayRecordButtonState::Stop && recordingClockRunning) {
        updateElapsedLabel();
        recordingClockRunning = false;
        updateElapsedLabel(true);
    }

    const bool isRecording = state == DisplayRecordButtonState::Stop;
    const uint32_t normalColor = isRecording ? 0xB91C1C : 0x004B87;
    const uint32_t pressedColor = isRecording ? 0x7F1010 : 0x00335C;
    const uint32_t borderColor = isRecording ? 0x6F0000 : 0x002E54;
    lv_obj_set_style_bg_color(ui_uiButtonSync, lv_color_hex(normalColor), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(ui_uiButtonSync, lv_color_hex(pressedColor), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(ui_uiButtonSync, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(ui_uiButtonSync, lv_color_hex(borderColor), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(ui_uiButtonSync, lv_color_hex(0x495360), LV_STATE_DISABLED);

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


bool displayConsumeDebugLogToggleRequest()
{
    const bool requested = debugLogToggleRequested;
    debugLogToggleRequested = false;
    return requested;
}

void displaySetDebugLogState(bool active, bool error)
{
    if (debugLogButton == nullptr || debugLogLabel == nullptr) return;
    const int state = error ? 2 : active ? 1 : 0;
    if (displayedDebugLogState == state) return;
    displayedDebugLogState = state;
    const uint32_t background = error ? 0xB91C1C : active ? 0x00643C : 0xFFFFFF;
    const uint32_t pressed = error ? 0x7F1010 : active ? 0x004426 : 0xDCE2E8;
    const uint32_t foreground = error || active ? 0xFFFFFF : 0x000000;
    lv_obj_set_style_bg_color(debugLogButton, lv_color_hex(background), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(debugLogButton, lv_color_hex(pressed), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(debugLogButton, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(debugLogLabel, lv_color_hex(foreground), 0);
    lv_label_set_text_static(debugLogLabel, error ? "DEBUG ERR" : active ? "DEBUG ON" : "DEBUG OFF");
}
