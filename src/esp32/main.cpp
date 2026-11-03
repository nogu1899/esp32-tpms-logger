#include <Arduino.h>
#include <Wire.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <esp_attr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <cstdint>
#include <ctime>
#include <cstdarg>
#include <cstdio>

#include "app_config.h"
#include "data_logger.h"
#include "debug_logger.h"
#include "display.h"
#include "nmea_parser.h"
#include "racebox_ble.h"
#include "rtc_clock.h"
#include "tpms_ble.h"
#include "tpms_config.h"

namespace {

enum DiagnosticStage : uint32_t {
    DiagBoot, DiagDisplay, DiagSettings, DiagRecordButton, DiagRaceBox,
    DiagTpms, DiagCsv, DiagRtc, DiagIdle, DiagStats, DiagDebugSd
};

// Survives some resets, not loss of power. This is a breadcrumb, not a backtrace.
struct ResetBreadcrumb {
    uint32_t magic;
    uint32_t stage;
    uint32_t uptimeMs;
};
RTC_NOINIT_ATTR volatile ResetBreadcrumb resetBreadcrumb;
constexpr uint32_t DIAG_MAGIC = 0x54504D53;
uint32_t stageStartedAt = 0;
uint32_t stageMaxMs[11] = {};
uint32_t lastHealthPrint = 0;
esp_reset_reason_t bootResetReason = ESP_RST_UNKNOWN;
uint32_t previousStage = UINT32_MAX;
uint32_t previousUptimeMs = 0;

void diagnosticStage(DiagnosticStage stage)
{
    const uint32_t now = millis();
    if (resetBreadcrumb.magic == DIAG_MAGIC && resetBreadcrumb.stage < 11) {
        const uint32_t elapsed = now - stageStartedAt;
        if (elapsed > stageMaxMs[resetBreadcrumb.stage]) {
            stageMaxMs[resetBreadcrumb.stage] = elapsed;
        }
    }
    resetBreadcrumb.stage = stage;
    resetBreadcrumb.uptimeMs = now;
    stageStartedAt = now;
}


void diagnosticPrintf(const char *format, ...) __attribute__((format(printf, 1, 2)));

void diagnosticPrintf(const char *format, ...)
{
    // Main-loop only. This is deliberately not an ESP-IDF/panic/ISR logging hook.
    char message[640];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (n < 0) return;
    if (static_cast<size_t>(n) >= sizeof(message)) {
        Serial.println("[DIAG] log line truncated");
    }
    Serial.print(message);
    const DiagnosticStage previous = static_cast<DiagnosticStage>(resetBreadcrumb.stage);
    diagnosticStage(DiagDebugSd);
    debugLoggerWrite(message);
    diagnosticStage(previous);
}

void logTpmsAssignments()
{
    const auto &assignments = tpmsConfigGetAssignments();
    static const char *const wheels[] = {"FL", "FR", "RL", "RR"};
    for (uint8_t wheel=0; wheel<TPMS_WHEEL_COUNT; ++wheel) {
        const uint8_t sensor = assignments.sensorForWheel[wheel];
        diagnosticPrintf("[ASSIGN] wheel=%s sensor=%s\n", wheels[wheel],
                         sensor<TPMS_SENSOR_COUNT ? TPMS_SENSOR_IDS[sensor] : "OFF");
    }
}

const char *resetReasonText(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_POWERON: return "POWERON";
        case ESP_RST_SW: return "SOFTWARE";
        case ESP_RST_PANIC: return "PANIC";
        case ESP_RST_INT_WDT: return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT: return "OTHER_WDT";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_EXT: return "EXTERNAL";
        case ESP_RST_USB: return "USB";
        case ESP_RST_JTAG: return "JTAG";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_EFUSE: return "EFUSE";
        case ESP_RST_PWR_GLITCH: return "POWER_GLITCH";
        case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
        default: return "OTHER";
    }
}

void diagnosticBoot()
{
    const esp_reset_reason_t reason = esp_reset_reason();
    bootResetReason = reason;
    Serial.printf("[DIAG BOOT] reset=%d (%s)\n",
                  static_cast<int>(reason), resetReasonText(reason));
    if (resetBreadcrumb.magic == DIAG_MAGIC) {
        previousStage = resetBreadcrumb.stage;
        previousUptimeMs = resetBreadcrumb.uptimeMs;
        Serial.printf("[DIAG PREVIOUS] stage=%lu entered_at_ms=%lu (retained hint only)\n",
                      static_cast<unsigned long>(resetBreadcrumb.stage),
                      static_cast<unsigned long>(resetBreadcrumb.uptimeMs));
    }
    resetBreadcrumb.magic = DIAG_MAGIC;
    resetBreadcrumb.stage = DiagBoot;
    resetBreadcrumb.uptimeMs = millis();
    stageStartedAt = millis();
}

void diagnosticHealth()
{
    if (millis() - lastHealthPrint < 5000) return;
    lastHealthPrint = millis();
    lv_mem_monitor_t lv{};
    lv_mem_monitor(&lv);
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    diagnosticPrintf(
        "[DIAG] reset=%d prev_stage=%lu prev_ms=%lu up_ms=%lu rec=%d heap=%u min=%u largest=%u "
        "lv_free=%u lv_big=%u lv_frag=%u loop_stack_min=%u "
        "display_max_ms=%lu ble_max_ms=%lu tpms_max_ms=%lu csv_max_ms=%lu rtc_max_ms=%lu debug_sd_max_ms=%lu\n",
        static_cast<int>(bootResetReason),
        static_cast<unsigned long>(previousStage),
        static_cast<unsigned long>(previousUptimeMs),
        static_cast<unsigned long>(millis()), dataLoggerIsRecording(),
        static_cast<unsigned>(heap_caps_get_free_size(caps)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(caps)),
        static_cast<unsigned>(lv.free_size),
        static_cast<unsigned>(lv.free_biggest_size),
        static_cast<unsigned>(lv.frag_pct),
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
        static_cast<unsigned long>(stageMaxMs[DiagDisplay]),
        static_cast<unsigned long>(stageMaxMs[DiagRaceBox]),
        static_cast<unsigned long>(stageMaxMs[DiagTpms]),
        static_cast<unsigned long>(stageMaxMs[DiagCsv]),
        static_cast<unsigned long>(stageMaxMs[DiagRtc]),
        static_cast<unsigned long>(stageMaxMs[DiagDebugSd]));
}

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
    diagnosticPrintf("[LOGGER] START aborted: %s\n", status);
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
        diagnosticPrintf(
            "[LOGGER] start rejected: %s\n",
            dataLoggerLastError()
        );

        displaySetStatus(
            "SD ERROR"
        );
        return;
    }

    diagnosticPrintf("[LOGGER] START requested\n");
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
    diagnosticPrintf("[LOGGER] STOP saved: %s\n", dataLoggerCurrentPath());
    debugLoggerFlush();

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

    diagnosticPrintf("[RACEBOX] state=%s\n", raceboxBleStateText(currentState));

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
    diagnosticPrintf("[TIME_SYNC] UTC=%04d-%02d-%02d %02d:%02d:%02d.%03u anchor_ms=%lu\n",
                     rmc.utc.tm_year+1900, rmc.utc.tm_mon+1, rmc.utc.tm_mday,
                     rmc.utc.tm_hour, rmc.utc.tm_min, rmc.utc.tm_sec,
                     static_cast<unsigned>(rmc.millisecond),
                     static_cast<unsigned long>(syncMonotonicMs));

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

        diagnosticPrintf(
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

    diagnosticPrintf(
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
    char raw[sizeof(reading.payload) * 3 + 1];
    size_t used = 0;
    for (uint8_t i=0; i<reading.payloadLength && i<sizeof(reading.payload); ++i) {
        const int n = snprintf(raw+used, sizeof(raw)-used, "%s%02X",
                               i ? " " : "", reading.payload[i]);
        if (n < 0 || static_cast<size_t>(n) >= sizeof(raw)-used) break;
        used += static_cast<size_t>(n);
    }
    raw[used] = '\0';
    diagnosticPrintf(
        "[TPMS] ID=%s MAC=%s P=%.4f bar (%.1f psi) T=%.1f C RSSI=%d received_ms=%lu raw=%s\n",
        reading.sensorId, reading.mac, reading.pressureBar, reading.pressurePsi,
        reading.temperatureC, reading.rssi,
        static_cast<unsigned long>(reading.receivedAtMs), raw);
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

    diagnosticPrintf(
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

    diagnosticBoot();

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
        diagnosticPrintf(
            "[LOGGER] boot storage check: %s\n",
            dataLoggerLastError()
        );
    }

    diagnosticStage(DiagDebugSd);
    debugLoggerBegin(static_cast<int>(bootResetReason), resetReasonText(bootResetReason),
                     previousStage, previousUptimeMs);
    displaySetDebugLogState(debugLoggerIsActive(), debugLoggerHasError());
    logTpmsAssignments();
    diagnosticStage(DiagBoot);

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
    diagnosticPrintf("[BOOT] setup complete\n");
}

// ==================================================
// loop
// ==================================================

void loop()
{
    // ==================================================
    // LVGL
    // ==================================================

    diagnosticStage(DiagDisplay);
    displayLoop();
    diagnosticStage(DiagSettings);

    if (displayConsumeDebugLogToggleRequest()) {
        diagnosticStage(DiagDebugSd);
        debugLoggerSetEnabled(!debugLoggerIsEnabled());
        diagnosticStage(DiagSettings);
        diagnosticPrintf("[DEBUG SD] state=%s path=%s error=%s\n",
                         debugLoggerHasError() ? "ERROR" : debugLoggerIsActive() ? "ON" : "OFF",
                         debugLoggerCurrentPath(), debugLoggerLastError());
        if (debugLoggerIsActive()) {
            logTpmsAssignments();
            diagnosticPrintf("[LOGGER] SNAPSHOT rec=%d csv=%s\n",
                             dataLoggerIsRecording(), dataLoggerCurrentPath());
        }
    }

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

            logTpmsAssignments();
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

    diagnosticStage(DiagRecordButton);
    handleRecordButton();

    // ==================================================
    // RaceBox
    // ==================================================

    diagnosticStage(DiagRaceBox);
    raceboxBleLoop();

    updateRaceBoxStatus();

    processRaceBoxRmc();

    // ==================================================
    // TPMS
    // ==================================================

    diagnosticStage(DiagTpms);
    tpmsBleLoop();

    processTpmsReadings();

    printTpmsDebugStats();

    // ==================================================
    // CSV writer
    // ==================================================

    diagnosticStage(DiagCsv);
    if (!dataLoggerLoop() &&
        recordingWorkflow ==
            RecordingWorkflowState::Recording) {

        diagnosticPrintf("[LOGGER] CSV ERROR: %s path=%s\n",
                         dataLoggerLastError(), dataLoggerCurrentPath());
        debugLoggerFlush();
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

    diagnosticStage(DiagRtc);
    if (rtcReady &&
        millis() - lastRtcUpdate >= 1000) {

        lastRtcUpdate =
            millis();

        updateRtcDisplay();
    }

    updateTemporaryStatus();

    diagnosticStage(DiagStats);
    diagnosticHealth();
    diagnosticStage(DiagDebugSd);
    debugLoggerLoop();
    diagnosticStage(DiagStats);
    displaySetDebugLogState(debugLoggerIsActive(), debugLoggerHasError());
    diagnosticStage(DiagIdle);
    delay(5);
}
