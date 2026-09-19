#include <Arduino.h>
#include <Wire.h>

#include <lvgl.h>
#include <Arduino_GFX_Library.h>

#include "TCA9554.h"
#include "TouchDrvFT6X36.hpp"
#include "SensorPCF85063.hpp"

#include <NimBLEDevice.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

#include <esp_heap_caps.h>

#include <atomic>
#include <string>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <sys/time.h>

extern "C" {
#include "../shared/ui/ui.h"
}


// ============================================================
// Waveshare ESP32-S3-Touch-LCD-3.5
// ============================================================

#define GFX_BL 6

#define SPI_MISO 2
#define SPI_MOSI 1
#define SPI_SCLK 5

#define LCD_CS   -1
#define LCD_DC   3
#define LCD_RST  -1

#define LCD_HOR_RES 320
#define LCD_VER_RES 480

#define I2C_SDA 8
#define I2C_SCL 7


// ============================================================
// RaceBox NMEA BLE
// ============================================================

static const NimBLEUUID RACEBOX_NMEA_SERVICE(
    "00001101-0000-1000-8000-00805F9B34FB"
);

static const NimBLEUUID RACEBOX_NMEA_TX(
    "00001103-0000-1000-8000-00805F9B34FB"
);


// ============================================================
// Hardware
// ============================================================

TCA9554 TCA(0x20);

SensorPCF85063 rtc;

TouchDrvFT6X36 touch;

Arduino_DataBus *bus =
    new Arduino_ESP32SPI(
        LCD_DC,
        LCD_CS,
        SPI_SCLK,
        SPI_MOSI,
        SPI_MISO
    );

Arduino_GFX *gfx =
    new Arduino_ST7796(
        bus,
        LCD_RST,
        0,          // rotation
        true,
        LCD_HOR_RES,
        LCD_VER_RES
    );


// ============================================================
// LVGL
// ============================================================

static lv_display_t *lvDisplay = nullptr;
static lv_indev_t *lvTouch = nullptr;

static uint16_t *drawBuffer = nullptr;

constexpr int DRAW_BUFFER_LINES = 80;

static uint32_t lvgl_tick_cb()
{
    return millis();
}


// ------------------------------------------------------------
// LCD flush
// ------------------------------------------------------------

static void display_flush_cb(
    lv_display_t *disp,
    const lv_area_t *area,
    uint8_t *px_map)
{
    uint32_t width =
        area->x2 - area->x1 + 1;

    uint32_t height =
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


// ------------------------------------------------------------
// Touch
// ------------------------------------------------------------

static void touch_read_cb(
    lv_indev_t *indev,
    lv_indev_data_t *data)
{
    int16_t x[1];
    int16_t y[1];

    uint8_t touched =
        touch.getPoint(x, y, 1);

    if (touched) {

        data->state =
            LV_INDEV_STATE_PRESSED;

        data->point.x = x[0];
        data->point.y = y[0];

    } else {

        data->state =
            LV_INDEV_STATE_RELEASED;
    }
}


// ------------------------------------------------------------
// LCD reset
// ------------------------------------------------------------

static void lcd_reset()
{
    TCA.write1(1, 1);
    delay(10);

    TCA.write1(1, 0);
    delay(10);

    TCA.write1(1, 1);
    delay(200);
}


// ============================================================
// RaceBox time sync
// ============================================================

struct RaceBoxUtcTime
{
    int year;
    int month;
    int day;

    int hour;
    int minute;
    int second;
};


enum class SyncEventType : uint8_t
{
    SEARCHING,

    CONNECTING,

    WAITING_TIME,

    TIME_RECEIVED,

    NOT_FOUND,

    CONNECT_FAILED,

    SERVICE_NOT_FOUND,

    CHARACTERISTIC_NOT_FOUND,

    SUBSCRIBE_FAILED,

    TIMEOUT
};


struct SyncEvent
{
    SyncEventType type;

    RaceBoxUtcTime time;
};


static QueueHandle_t syncEventQueue = nullptr;

static TaskHandle_t syncTaskHandle = nullptr;

static std::atomic<bool> syncRunning(false);

static std::atomic<bool> timeReceived(false);


// ------------------------------------------------------------
// UI threadへイベントを渡す
// ------------------------------------------------------------

static void postSyncEvent(
    SyncEventType type,
    const RaceBoxUtcTime *time = nullptr)
{
    if (!syncEventQueue) {
        return;
    }

    SyncEvent event {};

    event.type = type;

    if (time) {
        event.time = *time;
    }

    xQueueSend(
        syncEventQueue,
        &event,
        0
    );
}


// ============================================================
// NMEA parser
// ============================================================


// ------------------------------------------------------------
// NMEAの指定fieldを取得
//
// $GNRMC,123456.00,A,...,200926,...
//
// field 0 = $GNRMC
// field 1 = 123456.00
// field 2 = A
// ...
// ------------------------------------------------------------

static bool getNmeaField(
    const uint8_t *data,
    size_t length,
    int wantedField,
    char *output,
    size_t outputSize)
{
    int field = 0;
    size_t fieldStart = 0;

    for (size_t i = 0; i <= length; i++) {

        bool endField =
            (i == length) ||
            (data[i] == ',') ||
            (data[i] == '*');

        if (!endField) {
            continue;
        }

        if (field == wantedField) {

            size_t fieldLength =
                i - fieldStart;

            if (fieldLength >= outputSize) {
                fieldLength =
                    outputSize - 1;
            }

            memcpy(
                output,
                data + fieldStart,
                fieldLength
            );

            output[fieldLength] = '\0';

            return true;
        }

        field++;

        fieldStart = i + 1;

        if (i < length &&
            data[i] == '*') {
            break;
        }
    }

    return false;
}


// ------------------------------------------------------------
// RMC parsing
// ------------------------------------------------------------

static bool parseRmc(
    const uint8_t *data,
    size_t length,
    RaceBoxUtcTime &result)
{
    if (length < 10) {
        return false;
    }

    /*
       Talker IDはGP/GNなどがあり得るので、

       $??RMC

       で判定する。
    */

    if (data[0] != '$' ||
        data[3] != 'R' ||
        data[4] != 'M' ||
        data[5] != 'C') {

        return false;
    }


    char timeField[20] {};
    char statusField[8] {};
    char dateField[20] {};


    if (!getNmeaField(
            data,
            length,
            1,
            timeField,
            sizeof(timeField))) {

        return false;
    }


    if (!getNmeaField(
            data,
            length,
            2,
            statusField,
            sizeof(statusField))) {

        return false;
    }


    if (!getNmeaField(
            data,
            length,
            9,
            dateField,
            sizeof(dateField))) {

        return false;
    }


    /*
       RMC status

       A = valid
       V = warning / invalid
    */

    if (statusField[0] != 'A') {
        return false;
    }


    if (strlen(timeField) < 6 ||
        strlen(dateField) < 6) {

        return false;
    }


    // hhmmss

    result.hour =
        (timeField[0] - '0') * 10 +
        (timeField[1] - '0');

    result.minute =
        (timeField[2] - '0') * 10 +
        (timeField[3] - '0');

    result.second =
        (timeField[4] - '0') * 10 +
        (timeField[5] - '0');


    // ddmmyy

    result.day =
        (dateField[0] - '0') * 10 +
        (dateField[1] - '0');

    result.month =
        (dateField[2] - '0') * 10 +
        (dateField[3] - '0');

    int year =
        (dateField[4] - '0') * 10 +
        (dateField[5] - '0');

    result.year =
        2000 + year;


    if (result.year < 2024 ||
        result.month < 1 ||
        result.month > 12 ||
        result.day < 1 ||
        result.day > 31 ||
        result.hour > 23 ||
        result.minute > 59 ||
        result.second > 60) {

        return false;
    }


    return true;
}


// ============================================================
// BLE notification
// ============================================================

static void raceboxNotifyCallback(
    NimBLERemoteCharacteristic *characteristic,
    uint8_t *data,
    size_t length,
    bool isNotify)
{
    if (timeReceived.load()) {
        return;
    }


    RaceBoxUtcTime utc {};


    if (!parseRmc(
            data,
            length,
            utc)) {

        return;
    }


    bool expected = false;

    if (!timeReceived.compare_exchange_strong(
            expected,
            true)) {

        return;
    }


    Serial.printf(
        "RaceBox UTC: "
        "%04d/%02d/%02d "
        "%02d:%02d:%02d\n",
        utc.year,
        utc.month,
        utc.day,
        utc.hour,
        utc.minute,
        utc.second
    );


    postSyncEvent(
        SyncEventType::TIME_RECEIVED,
        &utc
    );


    if (syncTaskHandle) {
        xTaskNotifyGive(syncTaskHandle);
    }
}


// ============================================================
// BLE task
// ============================================================

static void raceboxSyncTask(void *)
{
    syncTaskHandle =
        xTaskGetCurrentTaskHandle();

    timeReceived = false;


    postSyncEvent(
        SyncEventType::SEARCHING
    );


    NimBLEScan *scan =
        NimBLEDevice::getScan();

    scan->clearResults();

    scan->setActiveScan(true);

    scan->setInterval(100);
    scan->setWindow(100);


    Serial.println(
        "Scanning RaceBox..."
    );


    NimBLEScanResults results =
        scan->getResults(10000);


    const NimBLEAdvertisedDevice *racebox =
        nullptr;


    for (int i = 0;
         i < results.getCount();
         i++) {

        const NimBLEAdvertisedDevice *device =
            results.getDevice(i);

        if (!device->haveName()) {
            continue;
        }


        std::string name =
            device->getName();


        Serial.printf(
            "BLE: %s RSSI=%d\n",
            name.c_str(),
            device->getRSSI()
        );


        if (name.rfind(
                "RaceBox Micro ",
                0) == 0) {

            racebox = device;

            break;
        }
    }


    if (!racebox) {

        postSyncEvent(
            SyncEventType::NOT_FOUND
        );

        syncRunning = false;
        syncTaskHandle = nullptr;

        vTaskDelete(nullptr);
        return;
    }


    Serial.printf(
        "Found: %s\n",
        racebox->getName().c_str()
    );


    postSyncEvent(
        SyncEventType::CONNECTING
    );


    NimBLEClient *client =
        NimBLEDevice::createClient();


    if (!client ||
        !client->connect(racebox)) {

        postSyncEvent(
            SyncEventType::CONNECT_FAILED
        );

        if (client) {
            NimBLEDevice::deleteClient(client);
        }

        syncRunning = false;
        syncTaskHandle = nullptr;

        vTaskDelete(nullptr);
        return;
    }


    Serial.println(
        "RaceBox connected"
    );


    NimBLERemoteService *service =
        client->getService(
            RACEBOX_NMEA_SERVICE
        );


    if (!service) {

        postSyncEvent(
            SyncEventType::SERVICE_NOT_FOUND
        );

        client->disconnect();
        NimBLEDevice::deleteClient(client);

        syncRunning = false;
        syncTaskHandle = nullptr;

        vTaskDelete(nullptr);
        return;
    }


    NimBLERemoteCharacteristic *tx =
        service->getCharacteristic(
            RACEBOX_NMEA_TX
        );


    if (!tx) {

        postSyncEvent(
            SyncEventType::CHARACTERISTIC_NOT_FOUND
        );

        client->disconnect();
        NimBLEDevice::deleteClient(client);

        syncRunning = false;
        syncTaskHandle = nullptr;

        vTaskDelete(nullptr);
        return;
    }


    postSyncEvent(
        SyncEventType::WAITING_TIME
    );


    if (!tx->subscribe(
            true,
            raceboxNotifyCallback)) {

        postSyncEvent(
            SyncEventType::SUBSCRIBE_FAILED
        );

        client->disconnect();
        NimBLEDevice::deleteClient(client);

        syncRunning = false;
        syncTaskHandle = nullptr;

        vTaskDelete(nullptr);
        return;
    }


    /*
       最大15秒、RMCの有効なGNSS時刻を待つ
    */

    uint32_t notified =
        ulTaskNotifyTake(
            pdTRUE,
            pdMS_TO_TICKS(15000)
        );


    if (notified == 0) {

        postSyncEvent(
            SyncEventType::TIMEOUT
        );
    }


    client->disconnect();

    NimBLEDevice::deleteClient(client);


    syncRunning = false;
    syncTaskHandle = nullptr;


    vTaskDelete(nullptr);
}


// ============================================================
// Sync開始
// ============================================================

static bool startRaceBoxSync()
{
    bool expected = false;

    if (!syncRunning.compare_exchange_strong(
            expected,
            true)) {

        return false;
    }


    BaseType_t result =
        xTaskCreate(
            raceboxSyncTask,
            "RaceBoxSync",
            8192,
            nullptr,
            1,
            nullptr
        );


    if (result != pdPASS) {

        syncRunning = false;

        return false;
    }


    return true;
}


// ============================================================
// UTC → ESP32 system time + PCF85063
// ============================================================

static bool applyRaceBoxTime(
    const RaceBoxUtcTime &utc)
{
    struct tm tmUtc {};

    tmUtc.tm_year =
        utc.year - 1900;

    tmUtc.tm_mon =
        utc.month - 1;

    tmUtc.tm_mday =
        utc.day;

    tmUtc.tm_hour =
        utc.hour;

    tmUtc.tm_min =
        utc.minute;

    tmUtc.tm_sec =
        utc.second;

    tmUtc.tm_isdst = 0;


    /*
       RaceBox = UTC
    */

    setenv(
        "TZ",
        "UTC0",
        1
    );

    tzset();


    time_t epoch =
        mktime(&tmUtc);


    if (epoch <= 0) {
        return false;
    }


    /*
       ESP32 system clock
    */

    struct timeval tv {};

    tv.tv_sec = epoch;
    tv.tv_usec = 0;

    settimeofday(
        &tv,
        nullptr
    );


    /*
       表示・RTCはJST
    */

    setenv(
        "TZ",
        "JST-9",
        1
    );

    tzset();


    struct tm jst {};

    localtime_r(
        &epoch,
        &jst
    );


    /*
       PCF85063へ保存
    */

    rtc.setDateTime(
        jst.tm_year + 1900,
        jst.tm_mon + 1,
        jst.tm_mday,
        jst.tm_hour,
        jst.tm_min,
        jst.tm_sec
    );


    Serial.printf(
        "JST: "
        "%04d/%02d/%02d "
        "%02d:%02d:%02d\n",
        jst.tm_year + 1900,
        jst.tm_mon + 1,
        jst.tm_mday,
        jst.tm_hour,
        jst.tm_min,
        jst.tm_sec
    );


    return true;
}


// ============================================================
// SquareLine button callback
// ============================================================

static void syncButtonClicked(
    lv_event_t *event)
{
    if (lv_event_get_code(event)
        != LV_EVENT_CLICKED) {

        return;
    }


    if (!startRaceBoxSync()) {

        lv_label_set_text(
            ui_LabelStatus,
            "Sync already running"
        );
    }
}


// ============================================================
// BLE → UIイベント処理
//
// LVGL APIはBLE taskから直接呼ばない。
// loop()側だけで操作する。
// ============================================================

static void processSyncEvents()
{
    SyncEvent event {};


    while (xQueueReceive(
               syncEventQueue,
               &event,
               0) == pdTRUE) {

        switch (event.type) {

        case SyncEventType::SEARCHING:

            lv_label_set_text(
                ui_LabelStatus,
                "Searching RaceBox..."
            );

            break;


        case SyncEventType::CONNECTING:

            lv_label_set_text(
                ui_LabelStatus,
                "Connecting..."
            );

            break;


        case SyncEventType::WAITING_TIME:

            lv_label_set_text(
                ui_LabelStatus,
                "Waiting GNSS time..."
            );

            break;


        case SyncEventType::TIME_RECEIVED:

            if (applyRaceBoxTime(
                    event.time)) {

                lv_label_set_text(
                    ui_LabelStatus,
                    "Time sync OK"
                );

            } else {

                lv_label_set_text(
                    ui_LabelStatus,
                    "Invalid GNSS time"
                );
            }

            break;


        case SyncEventType::NOT_FOUND:

            lv_label_set_text(
                ui_LabelStatus,
                "RaceBox not found"
            );

            break;


        case SyncEventType::CONNECT_FAILED:

            lv_label_set_text(
                ui_LabelStatus,
                "Connection failed"
            );

            break;


        case SyncEventType::SERVICE_NOT_FOUND:

            lv_label_set_text(
                ui_LabelStatus,
                "NMEA service not found"
            );

            break;


        case SyncEventType::CHARACTERISTIC_NOT_FOUND:

            lv_label_set_text(
                ui_LabelStatus,
                "NMEA TX not found"
            );

            break;


        case SyncEventType::SUBSCRIBE_FAILED:

            lv_label_set_text(
                ui_LabelStatus,
                "Subscribe failed"
            );

            break;


        case SyncEventType::TIMEOUT:

            lv_label_set_text(
                ui_LabelStatus,
                "GNSS time timeout"
            );

            break;
        }
    }
}


// ============================================================
// RTC表示
// ============================================================

static void updateClock()
{
    static uint32_t previousMillis = 0;

    if (millis() - previousMillis
        < 500) {

        return;
    }

    previousMillis = millis();


    RTC_DateTime datetime =
        rtc.getDateTime();


    char buffer[40];


    snprintf(
        buffer,
        sizeof(buffer),

        "%04d/%02d/%02d\n"
        "%02d:%02d:%02d",

        datetime.getYear(),
        datetime.getMonth(),
        datetime.getDay(),

        datetime.getHour(),
        datetime.getMinute(),
        datetime.getSecond()
    );


    lv_label_set_text(
        ui_LabelTime,
        buffer
    );
}


// ============================================================
// Setup
// ============================================================

void setup()
{
    Serial.begin(115200);

    delay(500);


    Serial.println();
    Serial.println(
        "ESP32 TPMS test"
    );


    // --------------------------------------------------------
    // I2C
    // --------------------------------------------------------

    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );


    // --------------------------------------------------------
    // RTC
    // --------------------------------------------------------

    if (!rtc.begin(Wire)) {

        Serial.println(
            "PCF85063 not found"
        );

        while (true) {
            delay(1000);
        }
    }


    RTC_DateTime currentRtc =
        rtc.getDateTime();


    /*
       RTCが未設定なら、とりあえず初期値を入れる。
       RaceBox同期後に上書きされる。
    */

    if (currentRtc.getYear() < 2024) {

        rtc.setDateTime(
            2026,
            1,
            1,
            0,
            0,
            0
        );
    }


    // --------------------------------------------------------
    // LCD reset
    // --------------------------------------------------------

    TCA.begin();

    TCA.pinMode1(
        1,
        OUTPUT
    );

    lcd_reset();


    // --------------------------------------------------------
    // Touch
    // --------------------------------------------------------

    if (!touch.begin(
            Wire,
            FT6X36_SLAVE_ADDRESS)) {

        Serial.println(
            "FT6336 not found"
        );

        while (true) {
            delay(1000);
        }
    }


    // --------------------------------------------------------
    // LCD
    // --------------------------------------------------------

    if (!gfx->begin()) {

        Serial.println(
            "gfx->begin failed"
        );

        while (true) {
            delay(1000);
        }
    }


    gfx->fillScreen(
        RGB565_BLACK
    );


    pinMode(
        GFX_BL,
        OUTPUT
    );

    digitalWrite(
        GFX_BL,
        HIGH
    );


    // --------------------------------------------------------
    // LVGL 9.5
    // --------------------------------------------------------

    lv_init();

    lv_tick_set_cb(
        lvgl_tick_cb
    );


    lvDisplay =
        lv_display_create(
            LCD_HOR_RES,
            LCD_VER_RES
        );


    lv_display_set_color_format(
        lvDisplay,
        LV_COLOR_FORMAT_RGB565
    );


    size_t drawBufferSize =
        LCD_HOR_RES *
        DRAW_BUFFER_LINES *
        sizeof(uint16_t);


    drawBuffer =
        static_cast<uint16_t *>(
            heap_caps_malloc(
                drawBufferSize,
                MALLOC_CAP_INTERNAL |
                MALLOC_CAP_8BIT
            )
        );


    if (!drawBuffer) {

        Serial.println(
            "LVGL buffer allocation failed"
        );

        while (true) {
            delay(1000);
        }
    }


    lv_display_set_buffers(
        lvDisplay,
        drawBuffer,
        nullptr,
        drawBufferSize,
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );


    lv_display_set_flush_cb(
        lvDisplay,
        display_flush_cb
    );


    // --------------------------------------------------------
    // LVGL Touch
    // --------------------------------------------------------

    lvTouch =
        lv_indev_create();


    lv_indev_set_type(
        lvTouch,
        LV_INDEV_TYPE_POINTER
    );


    lv_indev_set_read_cb(
        lvTouch,
        touch_read_cb
    );


    // --------------------------------------------------------
    // SquareLine UI
    // --------------------------------------------------------

    ui_init();


    lv_label_set_text(
        ui_LabelStatus,
        "RaceBox disconnected"
    );


    lv_obj_add_event_cb(
        ui_ButtonSync,
        syncButtonClicked,
        LV_EVENT_CLICKED,
        nullptr
    );


    // --------------------------------------------------------
    // BLE
    // --------------------------------------------------------

    syncEventQueue =
        xQueueCreate(
            8,
            sizeof(SyncEvent)
        );


    if (!syncEventQueue) {

        Serial.println(
            "Queue creation failed"
        );

        while (true) {
            delay(1000);
        }
    }


    NimBLEDevice::init(
        "ESP32 TPMS"
    );


    /*
       RaceBoxは大きめのBLE packetを推奨
    */

    NimBLEDevice::setMTU(
        185
    );


    Serial.println(
        "Setup done"
    );
}


// ============================================================
// Loop
// ============================================================

void loop()
{
    processSyncEvents();

    updateClock();

    lv_timer_handler();

    delay(5);
}