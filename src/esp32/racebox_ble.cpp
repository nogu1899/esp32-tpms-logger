#include "racebox_ble.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <cstring>
#include <string>

#include <freertos/FreeRTOS.h>

#include "app_config.h"

namespace {

NimBLEScan *bleScan =
    nullptr;

NimBLEClient *raceBoxClient =
    nullptr;

const NimBLEAdvertisedDevice *raceBoxDevice =
    nullptr;

NimBLERemoteCharacteristic *raceBoxTxCharacteristic =
    nullptr;

// ==================================================
// BLE callback -> loop event flags
// ==================================================

volatile bool raceBoxFoundEvent =
    false;

volatile bool scanEndedEvent =
    false;

volatile bool disconnectedEvent =
    false;

// ESP32側から意図的に切断した場合は、
// "BLE Disconnected" エラー表示へ遷移させない。
volatile bool intentionalDisconnect =
    false;

bool bleScanning =
    false;

bool raceBoxFoundThisScan =
    false;

RaceBoxState state =
    RaceBoxState::Idle;

// ==================================================
// BLE RX Ring Buffer
//
// Notification = NMEA 1文、とは限らないため、
// BLEパケット境界に依存しないストリームとして扱う。
// ==================================================

constexpr std::size_t RX_RING_SIZE =
    2048;

uint8_t rxRing[
    RX_RING_SIZE
];

std::size_t rxHead = 0;
std::size_t rxTail = 0;

portMUX_TYPE rxMux =
    portMUX_INITIALIZER_UNLOCKED;

// ==================================================
// NMEA line assembler
// ==================================================

constexpr std::size_t NMEA_LINE_SIZE =
    192;

char nmeaLine[
    NMEA_LINE_SIZE
];

std::size_t nmeaLineLength =
    0;

char latestRmcSentence[
    NMEA_LINE_SIZE
];

bool rmcSentenceReady =
    false;

void setState(
    RaceBoxState newState)
{
    state =
        newState;
}

void clearRxStream()
{
    portENTER_CRITICAL(
        &rxMux
    );

    rxHead = 0;
    rxTail = 0;

    portEXIT_CRITICAL(
        &rxMux
    );

    nmeaLineLength = 0;

    latestRmcSentence[0] =
        '\0';

    rmcSentenceReady =
        false;
}

bool isRmcSentence(
    const char *sentence)
{
    if (sentence == nullptr) {
        return false;
    }

    // "$" + 2文字talker ID + "RMC,"
    // GP/GN/GL/GA等を許容
    return
        sentence[0] == '$' &&
        sentence[1] != '\0' &&
        sentence[2] != '\0' &&
        sentence[3] == 'R' &&
        sentence[4] == 'M' &&
        sentence[5] == 'C' &&
        sentence[6] == ',';
}

void publishCompletedLine()
{
    if (nmeaLineLength == 0) {
        return;
    }

    // 末尾のCRを除去
    while (nmeaLineLength > 0 &&
           nmeaLine[
               nmeaLineLength - 1
           ] == '\r') {

        --nmeaLineLength;
    }

    nmeaLine[nmeaLineLength] =
        '\0';

    if (isRmcSentence(
            nmeaLine)) {

        std::strncpy(
            latestRmcSentence,
            nmeaLine,
            sizeof(latestRmcSentence) - 1
        );

        latestRmcSentence[
            sizeof(latestRmcSentence) - 1
        ] = '\0';

        rmcSentenceReady =
            true;
    }
}

void processStreamByte(
    char c)
{
    // '$' が来たら新しいNMEA文の開始として再同期
    if (c == '$') {

        nmeaLineLength = 0;

        nmeaLine[
            nmeaLineLength++
        ] = c;

        return;
    }

    // '$' をまだ見ていない
    if (nmeaLineLength == 0) {
        return;
    }

    if (c == '\n') {

        publishCompletedLine();

        nmeaLineLength = 0;

        return;
    }

    if (nmeaLineLength <
        NMEA_LINE_SIZE - 1) {

        nmeaLine[
            nmeaLineLength++
        ] = c;
    }
    else {
        // 異常に長い文は破棄して次の'$'待ち
        nmeaLineLength = 0;
    }
}

// ==================================================
// Notify callback
//
// BLE callback内ではLVGLやNMEA解析をしない。
// Ring Bufferへバイト列を積むだけ。
// ==================================================

void raceBoxNotifyCallback(
    NimBLERemoteCharacteristic *characteristic,
    uint8_t *data,
    std::size_t length,
    bool isNotify)
{
    (void)characteristic;
    (void)isNotify;

    portENTER_CRITICAL(
        &rxMux
    );

    for (std::size_t i = 0;
         i < length;
         ++i) {

        const std::size_t nextHead =
            (rxHead + 1) %
            RX_RING_SIZE;

        // Full:
        // 古い1byteを捨てて新しいデータを優先
        if (nextHead == rxTail) {

            rxTail =
                (rxTail + 1) %
                RX_RING_SIZE;
        }

        rxRing[rxHead] =
            data[i];

        rxHead =
            nextHead;
    }

    portEXIT_CRITICAL(
        &rxMux
    );
}

// ==================================================
// BLE Client callbacks
// ==================================================

class RaceBoxClientCallbacks :
    public NimBLEClientCallbacks
{
    void onConnect(
        NimBLEClient *client) override
    {
        (void)client;
    }

    void onDisconnect(
        NimBLEClient *client,
        int reason) override
    {
        (void)client;
        (void)reason;

        disconnectedEvent =
            true;
    }
};

RaceBoxClientCallbacks
    raceBoxClientCallbacks;

// ==================================================
// BLE Scan callbacks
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

        const std::string name =
            device->getName();

        if (name.rfind(
                RACEBOX_NAME_PREFIX,
                0
            ) != 0) {

            return;
        }

        raceBoxDevice =
            device;

        raceBoxFoundEvent =
            true;

        NimBLEDevice::getScan()->stop();
    }

    void onScanEnd(
        const NimBLEScanResults &results,
        int reason) override
    {
        (void)results;
        (void)reason;

        scanEndedEvent =
            true;
    }
};

RaceBoxScanCallbacks
    raceBoxScanCallbacks;

// ==================================================
// Connect / Subscribe
// ==================================================

bool connectRaceBox()
{
    if (raceBoxDevice == nullptr) {
        return false;
    }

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

        raceBoxClient->setConnectTimeout(
            5000
        );
    }

    if (raceBoxClient->isConnected()) {
        return true;
    }

    const bool result =
        raceBoxClient->connect(
            raceBoxDevice
        );

    return
        result &&
        raceBoxClient->isConnected();
}

bool subscribeRaceBoxTx()
{
    if (raceBoxClient == nullptr ||
        !raceBoxClient->isConnected()) {

        return false;
    }

    setState(
        RaceBoxState::FindingService
    );

    NimBLERemoteService *service =
        raceBoxClient->getService(
            RACEBOX_SERVICE_UUID
        );

    if (service == nullptr) {

        setState(
            RaceBoxState::ServiceError
        );

        return false;
    }

    setState(
        RaceBoxState::FindingTx
    );

    raceBoxTxCharacteristic =
        service->getCharacteristic(
            RACEBOX_TX_UUID
        );

    if (raceBoxTxCharacteristic ==
        nullptr) {

        setState(
            RaceBoxState::
                TxCharacteristicError
        );

        return false;
    }

    setState(
        RaceBoxState::Subscribing
    );

    bool subscribed =
        false;

    if (raceBoxTxCharacteristic
            ->canNotify()) {

        subscribed =
            raceBoxTxCharacteristic
                ->subscribe(
                    true,
                    raceBoxNotifyCallback
                );
    }
    else if (
        raceBoxTxCharacteristic
            ->canIndicate()) {

        subscribed =
            raceBoxTxCharacteristic
                ->subscribe(
                    false,
                    raceBoxNotifyCallback
                );
    }
    else {

        setState(
            RaceBoxState::SubscribeError
        );

        return false;
    }

    if (!subscribed) {

        setState(
            RaceBoxState::SubscribeError
        );

        return false;
    }

    setState(
        RaceBoxState::WaitingNmea
    );

    return true;
}

void processRxStream()
{
    uint8_t localBuffer[256];

    while (true) {

        std::size_t count =
            0;

        portENTER_CRITICAL(
            &rxMux
        );

        while (rxTail != rxHead &&
               count <
               sizeof(localBuffer)) {

            localBuffer[count++] =
                rxRing[rxTail];

            rxTail =
                (rxTail + 1) %
                RX_RING_SIZE;
        }

        portEXIT_CRITICAL(
            &rxMux
        );

        if (count == 0) {
            break;
        }

        for (std::size_t i = 0;
             i < count;
             ++i) {

            processStreamByte(
                static_cast<char>(
                    localBuffer[i]
                )
            );
        }
    }
}

} // namespace

bool raceboxBleBegin()
{
    NimBLEDevice::init("");

    bleScan =
        NimBLEDevice::getScan();

    if (bleScan == nullptr) {

        setState(
            RaceBoxState::InitError
        );

        return false;
    }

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

    clearRxStream();

    setState(
        RaceBoxState::Idle
    );

    return true;
}

void raceboxBleStartScan()
{
    if (bleScanning) {
        return;
    }

    // 既に接続・Subscribe済みなら、
    // 新たなscanは不要。次のRMCを待つ。
    if (raceBoxClient != nullptr &&
        raceBoxClient->isConnected() &&
        raceBoxTxCharacteristic != nullptr) {

        clearRxStream();

        setState(
            RaceBoxState::WaitingNmea
        );

        return;
    }

    if (bleScan == nullptr) {

        setState(
            RaceBoxState::InitError
        );

        return;
    }

    // TPMS側と同じNimBLE scannerを共有しているため、
    // RaceBox scan開始時にcallbackとscan設定を必ず取り戻す。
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

    // TPMS uses callback-only mode on this shared scanner. RaceBox keeps
    // the advertised-device pointer until connectRaceBox(), so retain results
    // during this finite (8 second) scan. TPMS clears them when it resumes.
    bleScan->setMaxResults(0xFF);

    raceBoxDevice =
        nullptr;

    raceBoxTxCharacteristic =
        nullptr;

    bleScan->clearResults();

    raceBoxFoundEvent =
        false;

    scanEndedEvent =
        false;

    disconnectedEvent =
        false;

    raceBoxFoundThisScan =
        false;

    clearRxStream();

    bleScanning =
        true;

    setState(
        RaceBoxState::Scanning
    );

    const bool started =
        bleScan->start(
            BLE_SCAN_TIME_MS,
            false,
            true
        );

    if (!started) {

        bleScanning =
            false;

        setState(
            RaceBoxState::ScanStartError
        );
    }
}

void raceboxBleLoop()
{
    if (raceBoxFoundEvent) {

        raceBoxFoundEvent =
            false;

        raceBoxFoundThisScan =
            true;

        bleScanning =
            false;

        setState(
            RaceBoxState::Connecting
        );

        if (!connectRaceBox()) {

            setState(
                RaceBoxState::ConnectError
            );

            return;
        }

        setState(
            RaceBoxState::Connected
        );

        if (!subscribeRaceBoxTx()) {
            return;
        }
    }

    if (scanEndedEvent) {

        scanEndedEvent =
            false;

        bleScanning =
            false;

        if (!raceBoxFoundThisScan) {

            setState(
                RaceBoxState::NotFound
            );
        }
    }

    processRxStream();

    if (disconnectedEvent) {

        disconnectedEvent =
            false;

        raceBoxTxCharacteristic =
            nullptr;

        clearRxStream();

        if (intentionalDisconnect) {

            // RTC同期完了後などの正常な切断。
            // UIは main.cpp 側の "RTC Synced" -> "Ready"
            // に任せるので、ここでは状態をエラーへ変えない。
            intentionalDisconnect =
                false;

        } else {

            // RaceBox電源OFFなどの予期しない切断
            setState(
                RaceBoxState::Disconnected
            );
        }
    }
}

bool raceboxBleDisconnect()
{
    // Client未作成または既に切断済みなら成功扱い
    if (raceBoxClient == nullptr ||
        !raceBoxClient->isConnected()) {

        raceBoxTxCharacteristic =
            nullptr;

        clearRxStream();

        return true;
    }

    intentionalDisconnect =
        true;

    const bool result =
        raceBoxClient->disconnect();

    if (!result) {

        intentionalDisconnect =
            false;

        return false;
    }

    return true;
}


RaceBoxState raceboxBleGetState()
{
    return state;
}

const char *raceboxBleStateText(
    RaceBoxState currentState)
{
    switch (currentState) {

        case RaceBoxState::Idle:
            return "Ready";

        case RaceBoxState::Scanning:
            return "Scanning...";

        case RaceBoxState::Connecting:
            return "Connecting...";

        case RaceBoxState::Connected:
            return "BLE Connected";

        case RaceBoxState::FindingService:
            return "Finding service...";

        case RaceBoxState::FindingTx:
            return "Finding TX...";

        case RaceBoxState::Subscribing:
            return "Subscribing...";

        case RaceBoxState::WaitingNmea:
            return "Waiting GPS...";

        case RaceBoxState::NotFound:
            return "RaceBox not found";

        case RaceBoxState::ScanStartError:
            return "Scan start ERROR";

        case RaceBoxState::ConnectError:
            return "Connect ERROR";

        case RaceBoxState::ServiceError:
            return "Service ERROR";

        case RaceBoxState::
            TxCharacteristicError:
            return "TX Char ERROR";

        case RaceBoxState::SubscribeError:
            return "Subscribe ERROR";

        case RaceBoxState::Disconnected:
            return "BLE Disconnected";

        case RaceBoxState::InitError:
            return "BLE init ERROR";
    }

    return "BLE ?";
}

bool raceboxBleConsumeRmcSentence(
    char *buffer,
    std::size_t bufferSize)
{
    if (!rmcSentenceReady ||
        buffer == nullptr ||
        bufferSize == 0) {

        return false;
    }

    std::strncpy(
        buffer,
        latestRmcSentence,
        bufferSize - 1
    );

    buffer[
        bufferSize - 1
    ] = '\0';

    rmcSentenceReady =
        false;

    return true;
}

