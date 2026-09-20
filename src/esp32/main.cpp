#include <Arduino.h>
#include <Wire.h>

#include <cstdio>
#include <cstdint>
#include <ctime>

#include "app_config.h"
#include "display.h"
#include "nmea_parser.h"
#include "racebox_ble.h"
#include "rtc_clock.h"
#include "tpms_ble.h"
#include "tpms_config.h"

namespace {

bool rtcReady =
    false;

uint32_t lastRtcUpdate =
    0;


uint32_t lastTpmsDebugPrint =
    0;

constexpr uint32_t TPMS_DEBUG_PRINT_INTERVAL_MS =
    2000;

RaceBoxState lastRaceBoxState =
    RaceBoxState::Idle;

// SYNCボタン押下後、
// 有効なRMCを1回受信してRTC設定するまでtrue
bool rtcSyncPending =
    false;

// ==================================================
// Temporary status
//
// "RTC Synced" を数秒表示したあと "Ready" へ戻す。
// millis() wrap-aroundにも対応した比較を使う。
// ==================================================

constexpr uint32_t RTC_SYNCED_MESSAGE_MS =
    3000;

bool returnToReadyPending =
    false;

uint32_t returnToReadyAt =
    0;


// ==================================================
// RTC display
// ==================================================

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


// ==================================================
// Temporary status helpers
// ==================================================

void cancelReturnToReady()
{
    returnToReadyPending =
        false;
}

void showRtcSyncedTemporarily()
{
    displaySetStatus(
        "RTC Synced"
    );

    returnToReadyAt =
        millis() +
        RTC_SYNCED_MESSAGE_MS;

    returnToReadyPending =
        true;
}

void updateTemporaryStatus()
{
    if (!returnToReadyPending) {
        return;
    }

    // signed差分にすることでmillis()のwrap-aroundに対応
    if (static_cast<int32_t>(
            millis() - returnToReadyAt
        ) < 0) {

        return;
    }

    returnToReadyPending =
        false;

    // 同期処理中ではない時だけReadyへ戻す
    if (!rtcSyncPending) {

        displaySetStatus(
            "Ready"
        );
    }
}


// ==================================================
// BLE error state
// ==================================================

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


// ==================================================
// RaceBox state -> UI status
// ==================================================

void updateRaceBoxStatus()
{
    const RaceBoxState currentState =
        raceboxBleGetState();

    if (currentState ==
        lastRaceBoxState) {

        return;
    }

    // BLE状態が新しく変わったなら、
    // 過去の "RTC Synced -> Ready" タイマーは無効化する。
    cancelReturnToReady();

    displaySetStatus(
        raceboxBleStateText(
            currentState
        )
    );

    if (isTerminalBleError(
            currentState)) {

        rtcSyncPending =
            false;

        // RaceBox処理が終わったのでTPMS scanを戻す。
        tpmsBleResume();
    }

    lastRaceBoxState =
        currentState;
}


// ==================================================
// RMC -> JST -> RTC
// ==================================================

void processRaceBoxRmc()
{
    char sentence[192];

    if (!raceboxBleConsumeRmcSentence(
            sentence,
            sizeof(sentence))) {

        return;
    }

    // BLE接続中はRMCを受信し続けるが、
    // RTC同期要求がない時は何もしない。
    if (!rtcSyncPending) {
        return;
    }

    NmeaRmcData rmc;

    if (!nmeaParseRmc(
            sentence,
            rmc)) {

        // 壊れた文、checksum不正などは無視して
        // 次のRMCを待つ。
        return;
    }

    // ==================================================
    // GPS Fix待ち
    //
    // RMC Status:
    //   A = Valid
    //   V = Invalid
    // ==================================================

    if (!rmc.navigationValid) {

        displaySetStatus(
            "Waiting GPS..."
        );

        return;
    }


    // ==================================================
    // UTC -> JST
    // ==================================================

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


    // ==================================================
    // RTC check
    // ==================================================

    if (!rtcReady) {

        displaySetStatus(
            "RTC ERROR"
        );

        rtcSyncPending =
            false;

        return;
    }


    // ==================================================
    // PCF85063へJSTを書き込み
    // ==================================================

    if (!rtcClockSet(
            jst)) {

        displaySetStatus(
            "RTC set ERROR"
        );

        rtcSyncPending =
            false;

        return;
    }


    // ==================================================
    // Success
    // ==================================================

    // RTCへ書いた直後に時刻表示も更新
    updateRtcDisplay();

    // 1回だけ同期
    rtcSyncPending =
        false;

    // ==================================================
    // RaceBoxを切断
    //
    // RaceBox Microは同時に複数のBLE Centralから
    // 接続できないため、RTC同期が済んだら即座に切断して
    // スマホアプリへ接続権を返す。
    // ==================================================

    const bool disconnected =
        raceboxBleDisconnect();

    if (!disconnected) {

        displaySetStatus(
            "BLE disconnect ERROR"
        );

        // RaceBox処理は終了したのでTPMS scanは再開する。
        tpmsBleResume();

        return;
    }

    // RaceBox切断直後はcontrollerが一時的にbusyでも、
    // tpmsBleLoop()が自動再試行する。
    tpmsBleResume();

    // 成功表示を3秒出してからReadyへ戻す
    showRtcSyncedTemporarily();
}


// ==================================================
// TPMS debug output
//
// First stage:
//   - receive all four known sensors
//   - decode pressure / temperature
//   - print to Serial
//
// Wheel assignment (FL/FR/RL/RR) is intentionally
// left for the next step.
// ==================================================

void printTpmsReading(
    const TpmsReading &reading)
{
    Serial.printf(
        "[TPMS] ID=%s MAC=%s P=%.3f bar (%.1f psi) T=%.1f C RSSI=%d raw=",
        reading.sensorId,
        reading.mac,
        reading.pressureBar,
        reading.pressurePsi,
        reading.temperatureC,
        reading.rssi
    );

    for (uint8_t i = 0;
         i < reading.payloadLength;
         ++i) {

        Serial.printf(
            "%02X",
            reading.payload[i]
        );

        if (i + 1 <
            reading.payloadLength) {

            Serial.print(' ');
        }
    }

    Serial.println();
}


void processTpmsReadings()
{
    TpmsReading reading;

    while (tpmsBleConsumeReading(
            reading)) {

        printTpmsReading(
            reading
        );

        // BLE callbackではLVGLを触らず、
        // main loop側でUIを更新する。
        const int8_t wheelIndex =
            tpmsConfigFindWheelForSensor(
                reading.sensorIndex
            );

        if (wheelIndex >= 0) {
            displaySetTpmsReading(
                static_cast<uint8_t>(wheelIndex),
                reading.pressureBar,
                reading.temperatureC
            );
        }
    }
}


// ==================================================
// Temporary TPMS scanner diagnostics
// ==================================================

void printTpmsDebugStats()
{
    const uint32_t now =
        millis();

    if (now -
        lastTpmsDebugPrint <
        TPMS_DEBUG_PRINT_INTERVAL_MS) {

        return;
    }

    lastTpmsDebugPrint =
        now;

    TpmsBleDebugStats stats{};

    tpmsBleGetDebugStats(
        stats
    );

    Serial.printf(
        "[TPMS DBG] scan=%s adv=%lu mfg=%lu ac=%lu known=%lu lastRSSI=%d age=%lums\n",
        stats.scanning ? "ON" : "OFF",
        static_cast<unsigned long>(
            stats.advertisementCount
        ),
        static_cast<unsigned long>(
            stats.manufacturerDataCount
        ),
        static_cast<unsigned long>(
            stats.manufacturer00AcCount
        ),
        static_cast<unsigned long>(
            stats.knownSensorCount
        ),
        stats.lastRssi,
        static_cast<unsigned long>(
            stats.lastAdvertisementAtMs == 0
                ? 0
                : now - stats.lastAdvertisementAtMs
        )
    );
}

} // namespace


// ==================================================
// setup
// ==================================================

void setup()
{
    Serial.begin(
        115200
    );

    Serial.println();
    Serial.println(
        "[BOOT] ESP32 TPMS logger started"
    );

    // LCD / Touch / RTCが共有するI2C
    Wire.begin(
        I2C_SDA,
        I2C_SCL
    );


    // ==================================================
    // Display
    // ==================================================

    if (!displayBegin()) {

        while (true) {
            delay(1000);
        }
    }


    // ==================================================
    // TPMS assignment configuration (NVS)
    // ==================================================

    if (!tpmsConfigBegin()) {
        displaySetStatus(
            "TPMS CFG ERROR"
        );
    }

    displaySetTpmsAssignments(
        tpmsConfigGetAssignments()
    );


    // ==================================================
    // RTC
    //
    // 起動直後は保存済みRTC時刻をそのまま表示する。
    // GPS同期はSYNCボタンを押した時だけ実行する。
    // ==================================================

    rtcReady =
        rtcClockBegin();

    if (rtcReady) {

        displaySetStatus(
            "Ready"
        );

        updateRtcDisplay();

    } else {

        displaySetStatus(
            "RTC ERROR"
        );
    }


    // ==================================================
    // RaceBox BLE
    // ==================================================

    if (!raceboxBleBegin()) {

        displaySetStatus(
            "BLE init ERROR"
        );
    }


    // ==================================================
    // TPMS BLE
    //
    // RaceBox側がNimBLEDevice::init()を担当するため、
    // raceboxBleBegin()の後で開始する。
    // ==================================================

    if (!tpmsBleBegin()) {

        displaySetStatus(
            "TPMS BLE ERROR"
        );
    }


    lastRaceBoxState =
        raceboxBleGetState();
}


// ==================================================
// loop
// ==================================================

void loop()
{
    // ==================================================
    // LVGL
    // ==================================================

    displayLoop();


    // ==================================================
    // TPMS settings SAVE
    // ==================================================

    TpmsAssignments requestedAssignments{};

    if (displayConsumeTpmsSettingsSave(
            requestedAssignments)) {

        if (tpmsConfigSaveAssignments(
                requestedAssignments)) {

            displaySetTpmsAssignments(
                tpmsConfigGetAssignments()
            );

            displaySetStatus(
                "TPMS Settings Saved"
            );

        } else {

            displaySetStatus(
                "TPMS Save ERROR"
            );
        }
    }


    // ==================================================
    // SYNC button
    //
    // 初回:
    //   Scan -> Connect -> Subscribe -> GPS待ち
    //
    // RaceBox接続維持中の2回目以降:
    //   再Scanせず次のRMCを待つ
    // ==================================================

    if (displayConsumeSyncRequest()) {

        cancelReturnToReady();

        rtcSyncPending =
            true;

        // ESP32にはBLE scannerが1つなので、
        // GPS同期中だけTPMSの連続scanを止めて
        // RaceBox側へscannerを渡す。
        tpmsBlePause();

        raceboxBleStartScan();
    }


    // ==================================================
    // RaceBox
    // ==================================================

    raceboxBleLoop();

    updateRaceBoxStatus();

    processRaceBoxRmc();


    // ==================================================
    // TPMS
    // ==================================================

    tpmsBleLoop();

    processTpmsReadings();

    printTpmsDebugStats();


    // ==================================================
    // RTC display
    // ==================================================

    if (rtcReady &&
        millis() - lastRtcUpdate >= 1000) {

        lastRtcUpdate =
            millis();

        updateRtcDisplay();
    }


    // ==================================================
    // Temporary UI messages
    // ==================================================

    updateTemporaryStatus();


    delay(5);
}
