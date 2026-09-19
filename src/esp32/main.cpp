#include <Arduino.h>
#include <Wire.h>

#include <ctime>

#include "app_config.h"
#include "display.h"
#include "rtc_clock.h"
#include "racebox_ble.h"

namespace {

bool rtcReady = false;

uint32_t lastRtcUpdate = 0;

RaceBoxState lastRaceBoxState =
    RaceBoxState::Idle;

void updateRtcDisplay()
{
    if (!rtcReady) {
        return;
    }

    std::tm timeInfo{};

    if (rtcClockRead(timeInfo)) {
        displaySetDateTime(timeInfo);
    }
}

void updateRaceBoxStatus()
{
    const RaceBoxState currentState =
        raceboxBleGetState();

    if (currentState != lastRaceBoxState) {

        displaySetStatus(
            raceboxBleStateText(
                currentState
            )
        );

        lastRaceBoxState =
            currentState;
    }

    char nmeaHeader[16];

    if (raceboxBleConsumeNmeaHeader(
            nmeaHeader,
            sizeof(nmeaHeader))) {

        char text[48];

        snprintf(
            text,
            sizeof(text),
            "NMEA RX %s",
            nmeaHeader
        );

        displaySetStatus(
            text
        );
    }
}

} // namespace

void setup()
{
    // LCD / Touch / RTC が共有するI2Cバス
    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );

    if (!displayBegin()) {
        // 画面自体の初期化に失敗した場合は、
        // ここで安全に停止。
        while (true) {
            delay(1000);
        }
    }

    rtcReady =
        rtcClockBegin();

    if (rtcReady) {
        displaySetStatus(
            "Ready"
        );
        updateRtcDisplay();
    }
    else {
        displaySetStatus(
            "RTC ERROR"
        );
    }

    if (!raceboxBleBegin()) {
        displaySetStatus(
            "BLE init ERROR"
        );
    }

    lastRaceBoxState =
        raceboxBleGetState();
}

void loop()
{
    // LVGL
    displayLoop();

    // SYNCボタン
    if (displayConsumeSyncRequest()) {
        raceboxBleStartScan();
    }

    // RaceBox BLE
    raceboxBleLoop();
    updateRaceBoxStatus();

    // RTC表示更新
    if (rtcReady &&
        millis() - lastRtcUpdate >= 1000) {

        lastRtcUpdate =
            millis();

        updateRtcDisplay();
    }

    delay(5);
}
