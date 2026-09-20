#include <Arduino.h>
#include <Wire.h>

#include <cstdio>
#include <ctime>

#include "app_config.h"
#include "display.h"
#include "nmea_parser.h"
#include "racebox_ble.h"
#include "rtc_clock.h"

namespace {

bool rtcReady =
    false;

uint32_t lastRtcUpdate =
    0;

RaceBoxState lastRaceBoxState =
    RaceBoxState::Idle;

// SYNCボタン押下後、
// 有効なRMCを1回受信してRTC設定するまでtrue
bool rtcSyncPending =
    false;

bool waitingGpsFixShown =
    false;

void updateRtcDisplay()
{
    if (!rtcReady) {
        return;
    }

    std::tm timeInfo{};

    if (rtcClockRead(
            timeInfo)) {

        displaySetDateTime(
            timeInfo
        );
    }
}

bool isTerminalBleError(
    RaceBoxState state)
{
    switch (state) {

        case RaceBoxState::NotFound:
        case RaceBoxState::ScanStartError:
        case RaceBoxState::ConnectError:
        case RaceBoxState::ServiceError:
        case RaceBoxState::
            TxCharacteristicError:
        case RaceBoxState::SubscribeError:
        case RaceBoxState::Disconnected:
        case RaceBoxState::InitError:
            return true;

        default:
            return false;
    }
}

void updateRaceBoxStatus()
{
    const RaceBoxState currentState =
        raceboxBleGetState();

    if (currentState ==
        lastRaceBoxState) {

        return;
    }

    displaySetStatus(
        raceboxBleStateText(
            currentState
        )
    );

    if (isTerminalBleError(
            currentState)) {

        rtcSyncPending =
            false;
    }

    lastRaceBoxState =
        currentState;
}

void processRaceBoxRmc()
{
    char sentence[192];

    if (!raceboxBleConsumeRmcSentence(
            sentence,
            sizeof(sentence))) {

        return;
    }

    // 接続中はRMCを受信し続けるが、
    // RTC同期要求がない時は何もしない。
    if (!rtcSyncPending) {
        return;
    }

    NmeaRmcData rmc;

    if (!nmeaParseRmc(
            sentence,
            rmc)) {

        // 壊れた文やchecksum不正は無視。
        // 次のRMCを待つ。
        return;
    }

    // RMC Status = V の間は
    // RTCを書き換えずGPS fixを待つ。
    if (!rmc.navigationValid) {

        if (!waitingGpsFixShown) {

            displaySetStatus(
                "Waiting GPS fix..."
            );

            waitingGpsFixShown =
                true;
        }

        return;
    }

    std::tm jst{};

    if (!nmeaAddHours(
            rmc.utc,
            JST_OFFSET_HOURS,
            jst)) {

        displaySetStatus(
            "Time convert ERROR"
        );

        rtcSyncPending =
            false;

        return;
    }

    if (!rtcReady) {

        displaySetStatus(
            "RTC ERROR"
        );

        rtcSyncPending =
            false;

        return;
    }

    if (!rtcClockSet(
            jst)) {

        displaySetStatus(
            "RTC set ERROR"
        );

        rtcSyncPending =
            false;

        return;
    }

    // RTCへ書いた直後に表示も更新
    updateRtcDisplay();

    displaySetStatus(
        "RTC Synced"
    );

    // 1回だけ同期
    rtcSyncPending =
        false;

    waitingGpsFixShown =
        false;
}

} // namespace

void setup()
{
    // LCD / Touch / RTCが共有するI2C
    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );

    if (!displayBegin()) {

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
    // ==================================================
    // LVGL
    // ==================================================

    displayLoop();

    // ==================================================
    // SYNC button
    // ==================================================

    if (displayConsumeSyncRequest()) {

        rtcSyncPending =
            true;

        waitingGpsFixShown =
            false;

        raceboxBleStartScan();
    }

    // ==================================================
    // RaceBox
    // ==================================================

    raceboxBleLoop();

    updateRaceBoxStatus();

    processRaceBoxRmc();

    // ==================================================
    // RTC display
    // ==================================================

    if (rtcReady &&
        millis() - lastRtcUpdate >= 1000) {

        lastRtcUpdate =
            millis();

        updateRtcDisplay();
    }

    delay(5);
}
