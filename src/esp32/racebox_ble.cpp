#include "racebox_ble.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <cstring>
#include <string>

#include <freertos/FreeRTOS.h>

#include "app_config.h"
#include "nmea_parser.h"

namespace {

NimBLEScan *bleScan = nullptr;
NimBLEClient *raceBoxClient = nullptr;

const NimBLEAdvertisedDevice *raceBoxDevice =
    nullptr;

NimBLERemoteCharacteristic *raceBoxTxCharacteristic =
    nullptr;

volatile bool raceBoxFoundEvent = false;
volatile bool scanEndedEvent = false;
volatile bool disconnectedEvent = false;

bool bleScanning = false;
bool raceBoxFoundThisScan = false;

RaceBoxState state =
    RaceBoxState::Idle;

constexpr std::size_t BLE_RX_BUFFER_SIZE = 160;

char bleRxBuffer[
    BLE_RX_BUFFER_SIZE
];

std::size_t bleRxLength = 0;

volatile bool bleRxEvent = false;

portMUX_TYPE bleRxMux =
    portMUX_INITIALIZER_UNLOCKED;

char latestNmeaHeader[16] = {};
bool nmeaHeaderReady = false;

void setState(RaceBoxState newState)
{
    state = newState;
}

void raceBoxNotifyCallback(
    NimBLERemoteCharacteristic *characteristic,
    uint8_t *data,
    std::size_t length,
    bool isNotify)
{
    (void)characteristic;
    (void)isNotify;

    std::size_t copyLength =
        length;

    if (copyLength >= BLE_RX_BUFFER_SIZE) {
        copyLength =
            BLE_RX_BUFFER_SIZE - 1;
    }

    portENTER_CRITICAL(
        &bleRxMux
    );

    memcpy(
        bleRxBuffer,
        data,
        copyLength
    );

    bleRxBuffer[copyLength] =
        '\0';

    bleRxLength =
        copyLength;

    bleRxEvent =
        true;

    portEXIT_CRITICAL(
        &bleRxMux
    );
}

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

    if (!result) {
        return false;
    }

    return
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
            RaceBoxState::TxCharacteristicError
        );

        return false;
    }

    setState(
        RaceBoxState::Subscribing
    );

    bool subscribed = false;

    if (raceBoxTxCharacteristic
            ->canNotify()) {

        subscribed =
            raceBoxTxCharacteristic
                ->subscribe(
                    true,
                    raceBoxNotifyCallback
                );
    }
    else if (raceBoxTxCharacteristic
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

void processBleRx()
{
    if (!bleRxEvent) {
        return;
    }

    char localBuffer[
        BLE_RX_BUFFER_SIZE
    ];

    std::size_t localLength = 0;

    portENTER_CRITICAL(
        &bleRxMux
    );

    localLength =
        bleRxLength;

    if (localLength >=
        BLE_RX_BUFFER_SIZE) {

        localLength =
            BLE_RX_BUFFER_SIZE - 1;
    }

    memcpy(
        localBuffer,
        bleRxBuffer,
        localLength
    );

    localBuffer[localLength] =
        '\0';

    bleRxEvent =
        false;

    portEXIT_CRITICAL(
        &bleRxMux
    );

    setState(
        RaceBoxState::BleDataReceived
    );

    char header[16];

    if (nmeaFindHeader(
            localBuffer,
            localLength,
            header,
            sizeof(header))) {

        strncpy(
            latestNmeaHeader,
            header,
            sizeof(latestNmeaHeader) - 1
        );

        latestNmeaHeader[
            sizeof(latestNmeaHeader) - 1
        ] = '\0';

        nmeaHeaderReady =
            true;

        setState(
            RaceBoxState::NmeaReceived
        );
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

    if (raceBoxClient != nullptr &&
        raceBoxClient->isConnected()) {

        setState(
            RaceBoxState::Connected
        );

        return;
    }

    if (bleScan == nullptr) {
        setState(
            RaceBoxState::InitError
        );
        return;
    }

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

    nmeaHeaderReady =
        false;

    latestNmeaHeader[0] =
        '\0';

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

        subscribeRaceBoxTx();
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

    processBleRx();

    if (disconnectedEvent) {

        disconnectedEvent =
            false;

        raceBoxTxCharacteristic =
            nullptr;

        nmeaHeaderReady =
            false;

        latestNmeaHeader[0] =
            '\0';

        setState(
            RaceBoxState::Disconnected
        );
    }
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
            return "Waiting NMEA...";

        case RaceBoxState::BleDataReceived:
            return "BLE RX";

        case RaceBoxState::NmeaReceived:
            return "NMEA RX";

        case RaceBoxState::NotFound:
            return "RaceBox not found";

        case RaceBoxState::ScanStartError:
            return "Scan start ERROR";

        case RaceBoxState::ConnectError:
            return "Connect ERROR";

        case RaceBoxState::ServiceError:
            return "Service ERROR";

        case RaceBoxState::TxCharacteristicError:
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

bool raceboxBleConsumeNmeaHeader(
    char *buffer,
    std::size_t bufferSize)
{
    if (!nmeaHeaderReady ||
        buffer == nullptr ||
        bufferSize == 0) {

        return false;
    }

    strncpy(
        buffer,
        latestNmeaHeader,
        bufferSize - 1
    );

    buffer[
        bufferSize - 1
    ] = '\0';

    nmeaHeaderReady =
        false;

    return true;
}
