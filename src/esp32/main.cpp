#include <Arduino.h>
#include <Wire.h>
#include <time.h>
#include <string>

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
// RaceBox Micro
// ==================================================

#define RACEBOX_NAME_PREFIX "RaceBox Micro "

static constexpr uint32_t BLE_SCAN_TIME_MS = 8000;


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
// ★ 必須
// LVGL描画バッファを正しくアラインする
//
// ==================================================

alignas(LV_DRAW_BUF_ALIGN)
static uint8_t draw_buf[
    SCREEN_WIDTH * 40 * 2
];


// ==================================================
// RTC
// ==================================================

bool rtcReady = false;

uint32_t lastRtcUpdate = 0;


// ==================================================
// BLE
// ==================================================

NimBLEScan *bleScan = nullptr;

NimBLEClient *raceBoxClient = nullptr;

const NimBLEAdvertisedDevice *raceBoxDevice = nullptr;


// SYNCボタン → loop()
volatile bool requestBleScan = false;


// BLE callback → loop()
volatile bool raceBoxFoundEvent = false;
volatile bool scanEndedEvent = false;
volatile bool disconnectedEvent = false;


// 通常処理側
bool bleScanning = false;
bool raceBoxFoundThisScan = false;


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

        // 物理 320x480
        // ↓
        // 横画面 480x320

        int16_t screen_x =
            raw_y;

        int16_t screen_y =
            (LCD_PHYS_WIDTH - 1) - raw_x;


        if (screen_x < 0) {
            screen_x = 0;
        }

        if (screen_x >= SCREEN_WIDTH) {
            screen_x = SCREEN_WIDTH - 1;
        }

        if (screen_y < 0) {
            screen_y = 0;
        }

        if (screen_y >= SCREEN_HEIGHT) {
            screen_y = SCREEN_HEIGHT - 1;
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
// BLE Client Callback
// ==================================================

class RaceBoxClientCallbacks :
    public NimBLEClientCallbacks
{
    void onConnect(
        NimBLEClient *client) override
    {
        // UI操作はここでは行わない
    }


    void onDisconnect(
        NimBLEClient *client,
        int reason) override
    {
        disconnectedEvent = true;
    }
};


RaceBoxClientCallbacks raceBoxClientCallbacks;


// ==================================================
// BLE Scan Callback
// ==================================================

class RaceBoxScanCallbacks :
    public NimBLEScanCallbacks
{
    void onResult(
        const NimBLEAdvertisedDevice *device) override
    {
        if (!device->haveName()) {
            return;
        }


        std::string name =
            device->getName();


        // "RaceBox Micro " で始まる機器のみ

        if (name.rfind(
                RACEBOX_NAME_PREFIX,
                0
            ) != 0) {

            return;
        }


        // ------------------------------------------
        // RaceBox発見
        // ------------------------------------------

        raceBoxDevice =
            device;

        raceBoxFoundEvent =
            true;


        // 接続前にスキャン停止
        NimBLEDevice::getScan()->stop();
    }


    void onScanEnd(
        const NimBLEScanResults &results,
        int reason) override
    {
        scanEndedEvent =
            true;
    }
};


RaceBoxScanCallbacks raceBoxScanCallbacks;


// ==================================================
// RaceBox Scan Start
// ==================================================

void startRaceBoxScan()
{
    if (bleScanning) {
        return;
    }


    // すでに接続済みなら何もしない

    if (raceBoxClient != nullptr &&
        raceBoxClient->isConnected()) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "BLE Connected"
        );

        return;
    }


    if (bleScan == nullptr) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "BLE ERROR"
        );

        return;
    }


    // ----------------------------------------------
    // 前回の結果を破棄
    // ----------------------------------------------

    raceBoxDevice = nullptr;

    bleScan->clearResults();


    raceBoxFoundEvent = false;
    scanEndedEvent = false;

    raceBoxFoundThisScan = false;

    bleScanning = true;


    lv_label_set_text(
        ui_uiLabelStatus,
        "Scanning..."
    );


    // ----------------------------------------------
    // Scan start
    // ----------------------------------------------

    bool started =
        bleScan->start(
            BLE_SCAN_TIME_MS,
            false,
            true
        );


    if (!started) {

        bleScanning = false;

        lv_label_set_text(
            ui_uiLabelStatus,
            "Scan start ERROR"
        );
    }
}


// ==================================================
// RaceBox Connect
// ==================================================

bool connectRaceBox()
{
    if (raceBoxDevice == nullptr) {
        return false;
    }


    // ----------------------------------------------
    // Client作成
    // ----------------------------------------------

    if (raceBoxClient == nullptr) {

        raceBoxClient =
            NimBLEDevice::createClient();


        if (raceBoxClient == nullptr) {
            return false;
        }


        raceBoxClient->setClientCallbacks(
            &raceBoxClientCallbacks,
            false
        );


        // 接続タイムアウト 5秒
        raceBoxClient->setConnectTimeout(
            5000
        );
    }


    // ----------------------------------------------
    // 既に接続済み
    // ----------------------------------------------

    if (raceBoxClient->isConnected()) {
        return true;
    }


    // ----------------------------------------------
    // RaceBoxへ接続
    // ----------------------------------------------

    bool result =
        raceBoxClient->connect(
            raceBoxDevice
        );


    if (!result) {
        return false;
    }


    return raceBoxClient->isConnected();
}


// ==================================================
// SquareLine SYNC Button
// ==================================================

void sync_button_event_cb(
    lv_event_t *e)
{
    if (lv_event_get_code(e) ==
        LV_EVENT_CLICKED) {

        if (!bleScanning) {

            requestBleScan =
                true;
        }
    }
}


// ==================================================
// setup
// ==================================================

void setup()
{
    // ==================================================
    // I2C
    // ==================================================

    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );


    // ==================================================
    // RTC
    // ==================================================

    rtcReady = rtc.begin(
        Wire,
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
    // LCD Reset
    // ==================================================

    lcd_reset();


    // ==================================================
    // Touch
    // ==================================================

    touch.begin(
        Wire,
        FT6X36_SLAVE_ADDRESS
    );


    // ==================================================
    // LCD
    // ==================================================

    gfx->begin();

    gfx->setRotation(1);

    gfx->fillScreen(
        gfx->color565(
            0,
            0,
            0
        )
    );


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
    // Touch input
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
    // RTC表示
    // --------------------------------------------------

    if (rtcReady) {

        lv_label_set_text(
            ui_uiLabelStatus,
            "Ready"
        );

        updateRtcDisplay();

    } else {

        lv_label_set_text(
            ui_uiLabelStatus,
            "RTC ERROR"
        );

        lv_label_set_text(
            ui_uiLabelTime,
            "--/--/--\n--:--:--"
        );
    }


    // --------------------------------------------------
    // SYNC button
    // --------------------------------------------------

    lv_obj_add_event_cb(
        ui_uiButtonSync,
        sync_button_event_cb,
        LV_EVENT_CLICKED,
        nullptr
    );


    // ==================================================
    // NimBLE
    // ==================================================

    NimBLEDevice::init("");


    bleScan =
        NimBLEDevice::getScan();


    if (bleScan != nullptr) {

        bleScan->setScanCallbacks(
            &raceBoxScanCallbacks,
            false
        );


        bleScan->setActiveScan(
            true
        );


        bleScan->setInterval(
            100
        );


        bleScan->setWindow(
            100
        );


        // 今回はAdvertisedDeviceへのポインタを
        // 接続処理で使用するので、
        // scan resultsを保持する。
        //
        // setMaxResults(0) は使用しない。

    } else {

        lv_label_set_text(
            ui_uiLabelStatus,
            "BLE init ERROR"
        );
    }
}


// ==================================================
// loop
// ==================================================

void loop()
{
    // ==================================================
    // LVGL
    // ==================================================

    lv_timer_handler();


    // ==================================================
    // RTC
    // ==================================================

    if (rtcReady) {

        if (millis() - lastRtcUpdate >= 1000) {

            lastRtcUpdate =
                millis();

            updateRtcDisplay();
        }
    }


    // ==================================================
    // SYNC → Scan
    // ==================================================

    if (requestBleScan) {

        requestBleScan =
            false;

        startRaceBoxScan();
    }


    // ==================================================
    // RaceBox found
    // ==================================================

    if (raceBoxFoundEvent) {

        raceBoxFoundEvent =
            false;

        raceBoxFoundThisScan =
            true;

        bleScanning =
            false;


        lv_label_set_text(
            ui_uiLabelStatus,
            "Connecting..."
        );


        // Connecting... を一度描画
        lv_timer_handler();

        delay(50);


        // ------------------------------------------
        // 接続
        // ------------------------------------------

        if (connectRaceBox()) {

            lv_label_set_text(
                ui_uiLabelStatus,
                "BLE Connected"
            );

        } else {

            lv_label_set_text(
                ui_uiLabelStatus,
                "Connect ERROR"
            );
        }
    }


    // ==================================================
    // Scan end
    // ==================================================

    if (scanEndedEvent) {

        scanEndedEvent =
            false;

        bleScanning =
            false;


        if (!raceBoxFoundThisScan) {

            lv_label_set_text(
                ui_uiLabelStatus,
                "RaceBox not found"
            );
        }
    }


    // ==================================================
    // Disconnect
    // ==================================================

    if (disconnectedEvent) {

        disconnectedEvent =
            false;


        lv_label_set_text(
            ui_uiLabelStatus,
            "BLE Disconnected"
        );
    }


    delay(5);
}