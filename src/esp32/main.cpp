#include <Arduino.h>
#include <Wire.h>

#include <cstdint>
#include <ctime>

#include "app_config.h"
#include "data_logger.h"
#include "display.h"
#include "nmea_parser.h"
#include "racebox_ble.h"
#include "rtc_clock.h"
#include "tpms_ble.h"
#include "tpms_config.h"

namespace {

bool rtcReady = false;
uint32_t lastRtcUpdate = 0;

uint32_t lastTpmsDebugPrint = 0;

constexpr uint32_t TPMS_DEBUG_PRINT_INTERVAL_MS =
    2000;

RaceBoxState lastRaceBoxState =
    RaceBoxState::Idle;

enum class RecordingWorkflowState : uint8_t
{
    Idle,
    SyncingGps,
    Recording
};

RecordingWorkflowState recordingWorkflow =
    RecordingWorkflowState::Idle;

// ==================================================
// Temporary status message
// ==================================================

constexpr uint32_t TEMP_STATUS_MESSAGE_MS =
    3000;

bool returnToReadyPending = false;
uint32_t returnToReadyAt = 0;

void cancelReturnToReady()
{
    returnToReadyPending = false;
}

void showStatusTemporarily(
    const char *text)
{
    displaySetStatus(text);

    returnToReadyAt =
        millis() +
        TEMP_STATUS_MESSAGE_MS;

    returnToReadyPending = true;
}

void updateTemporaryStatus()
{
    if (!returnToReadyPending) {
        return;
    }

    if (static_cast<int32_t>(
            millis() - returnToReadyAt
        ) < 0) {

        return;
    }

    returnToReadyPending = false;

    if (recordingWorkflow ==
        RecordingWorkflowState::Idle) {

        displaySetStatus(
            "Ready"
        );
    }
}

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
// UI / workflow helpers
// ==================================================

void setIdleUi()
{
    displaySetRecordButtonState(
        DisplayRecordButtonState::Start
    );

    displaySetTpmsSettingsEnabled(
        true
    );
}

void abortRecordingStart(
    const char *status,
    bool disconnectRaceBox = true)
{
    if (disconnectRaceBox) {
        raceboxBleDisconnect();
    }

    tpmsBleResume();

    recordingWorkflow =
        RecordingWorkflowState::Idle;

    setIdleUi();

    displaySetStatus(
        status
    );
}

bool isTerminalBleError(
    RaceBoxState state)
{
    switch (state) {

        case RaceBoxState::NotFound:
        case RaceBoxState::ScanStartError:
        case RaceBoxState::ConnectError:
        case RaceBoxState::ServiceError:
        case RaceBoxState::TxCharacteristicError:
        case RaceBoxState::SubscribeError:
        case RaceBoxState::Disconnected:
        case RaceBoxState::InitError:
            return true;

        default:
            return false;
    }
}

// ==================================================
// START / STOP
// ==================================================

void startRecordingSequence()
{
    cancelReturnToReady();

    if (!rtcReady) {
        displaySetStatus(
            "RTC ERROR"
        );
        return;
    }

    // Check the card before taking BLE scanning away from TPMS.
    // dataLoggerBegin() is idempotent and retries if the card was inserted
    // after boot.
    if (!dataLoggerBegin()) {
        Serial.printf(
            "[LOGGER] start rejected: %s\n",
            dataLoggerLastError()
        );

        displaySetStatus(
            "SD ERROR"
        );
        return;
    }

    recordingWorkflow =
        RecordingWorkflowState::SyncingGps;

    displaySetTpmsSettingsEnabled(
        false
    );

    displaySetRecordButtonState(
        DisplayRecordButtonState::Syncing
    );

    displaySetStatus(
        "Scanning..."
    );

    // ESP32 has one BLE scanner. Give it to RaceBox during GPS sync.
    tpmsBlePause();

    raceboxBleStartScan();
}

void stopRecording()
{
    dataLoggerStop();

    recordingWorkflow =
        RecordingWorkflowState::Idle;

    setIdleUi();

    showStatusTemporarily(
        "Saved"
    );
}

void handleRecordButton()
{
    if (!displayConsumeRecordButtonRequest()) {
        return;
    }

    switch (recordingWorkflow) {

        case RecordingWorkflowState::Idle:
            startRecordingSequence();
            break;

        case RecordingWorkflowState::Recording:
            stopRecording();
            break;

        case RecordingWorkflowState::SyncingGps:
            // Button is disabled in this state.
            break;
    }
}

// ==================================================
// RaceBox state -> UI
// ==================================================

void updateRaceBoxStatus()
{
    const RaceBoxState currentState =
        raceboxBleGetState();

    if (currentState ==
        lastRaceBoxState) {

        return;
    }

    lastRaceBoxState =
        currentState;

    // RaceBox is only user-visible while START is performing GPS sync.
    // After successful sync we intentionally disconnect it so RaceChrono
    // can use the receiver.
    if (recordingWorkflow !=
        RecordingWorkflowState::SyncingGps) {

        return;
    }

    displaySetStatus(
        raceboxBleStateText(
            currentState
        )
    );

    if (isTerminalBleError(
            currentState)) {

        abortRecordingStart(
            raceboxBleStateText(
                currentState
            ),
            false
        );
    }
}

// ==================================================
// RaceBox RMC -> RTC + CSV time anchor
// ==================================================

void processRaceBoxRmc()
{
    char sentence[192];

    if (!raceboxBleConsumeRmcSentence(
            sentence,
            sizeof(sentence))) {

        return;
    }

    if (recordingWorkflow !=
        RecordingWorkflowState::SyncingGps) {

        return;
    }

    NmeaRmcData rmc{};

    if (!nmeaParseRmc(
            sentence,
            rmc)) {

        return;
    }

    if (!rmc.navigationValid) {
        displaySetStatus(
            "Waiting GPS..."
        );
        return;
    }

    // Capture millis() as close as possible to accepting this GPS time.
    // The logger then advances Unix time from this anchor with millis().
    const uint32_t syncMonotonicMs =
        millis();

    std::tm jst{};

    if (!nmeaAddHours(
            rmc.utc,
            JST_OFFSET_HOURS,
            jst)) {

        abortRecordingStart(
            "Time convert ERROR"
        );
        return;
    }

    if (!rtcClockSet(
            jst)) {

        abortRecordingStart(
            "RTC set ERROR"
        );
        return;
    }

    updateRtcDisplay();

    // Release RaceBox immediately. RaceChrono can take it from here.
    if (!raceboxBleDisconnect()) {
        abortRecordingStart(
            "BLE disconnect ERROR",
            false
        );
        return;
    }

    // Restore TPMS scanning before opening the recording session.
    tpmsBleResume();

    if (!dataLoggerStart(
            rmc.utc,
            rmc.millisecond,
            syncMonotonicMs,
            jst)) {

        Serial.printf(
            "[LOGGER] start failed: %s\n",
            dataLoggerLastError()
        );

        abortRecordingStart(
            "SD ERROR",
            false
        );
        return;
    }

    recordingWorkflow =
        RecordingWorkflowState::Recording;

    displaySetRecordButtonState(
        DisplayRecordButtonState::Stop
    );

    displaySetStatus(
        "Recording"
    );

    Serial.printf(
        "[LOGGER] START complete: %s\n",
        dataLoggerCurrentPath()
    );
}

// ==================================================
// TPMS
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
    TpmsReading reading{};

    while (tpmsBleConsumeReading(
            reading)) {

        printTpmsReading(
            reading
        );

        // Assignment maps a physical sensor ID onto FL/FR/RL/RR.
        const int8_t wheelIndex =
            tpmsConfigFindWheelForSensor(
                reading.sensorIndex
            );

        if (wheelIndex < 0) {
            continue;
        }

        const uint8_t wheel =
            static_cast<uint8_t>(
                wheelIndex
            );

        displaySetTpmsReading(
            wheel,
            reading.pressureBar,
            reading.temperatureC
        );

        dataLoggerUpdateTpmsReading(
            wheel,
            reading.pressureBar,
            reading.temperatureC,
            reading.rssi,
            reading.receivedAtMs
        );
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
    // microSD
    //
    // Missing card is not fatal at boot. START retries and shows SD ERROR.
    // ==================================================

    if (!dataLoggerBegin()) {
        Serial.printf(
            "[LOGGER] boot storage check: %s\n",
            dataLoggerLastError()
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
    // RaceBox owns NimBLEDevice::init(), so start this afterwards.
    // ==================================================

    if (!tpmsBleBegin()) {
        displaySetStatus(
            "TPMS BLE ERROR"
        );
    }

    lastRaceBoxState =
        raceboxBleGetState();

    setIdleUi();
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
    // TPMS assignment save
    // ==================================================

    TpmsAssignments requestedAssignments{};

    if (displayConsumeTpmsSettingsSave(
            requestedAssignments)) {

        if (tpmsConfigSaveAssignments(
                requestedAssignments)) {

            displaySetTpmsAssignments(
                tpmsConfigGetAssignments()
            );

            showStatusTemporarily(
                "TPMS Settings Saved"
            );

        } else {

            displaySetStatus(
                "TPMS Save ERROR"
            );
        }
    }

    // ==================================================
    // START / STOP button
    // ==================================================

    handleRecordButton();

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
    // CSV writer
    // ==================================================

    if (!dataLoggerLoop() &&
        recordingWorkflow ==
            RecordingWorkflowState::Recording) {

        recordingWorkflow =
            RecordingWorkflowState::Idle;

        setIdleUi();

        displaySetStatus(
            "SD write ERROR"
        );
    }

    // ==================================================
    // RTC display
    // ==================================================

    if (rtcReady &&
        millis() - lastRtcUpdate >= 1000) {

        lastRtcUpdate =
            millis();

        updateRtcDisplay();
    }

    updateTemporaryStatus();

    delay(5);
}
