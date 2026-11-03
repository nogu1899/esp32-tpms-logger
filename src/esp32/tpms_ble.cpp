#include "tpms_ble.h"
#include "tpms_config.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include <freertos/FreeRTOS.h>

namespace {

// ==================================================
// Known TPMS protocol
// ==================================================
//
// BLE Manufacturer ID: 0x00AC
//
// Bleak/PC側で確認したpayload（company IDを除く）:
//
//   LYTPMS / Wicarlink Type D format (company ID excluded):
//   byte[1] = low pressure count, 3.144 kPa / LSB
//   byte[6] = high pressure flag (0 or 1; 1 adds 256 counts)
//   byte[2] = temperature in Celsius + 55
//
//   last 6 bytes = sensor MAC in reverse byte order
//
// Example:
//   bc 4e 54 02 0a 63 00 e9 28 11 11 11 1b 52 5b
//
//   pressure raw = 0x4e = 78 -> 245.232 kPa -> 2.45232 bar
//   temp raw     = 0x54 = 84 -> 29 C
//
// Reference implementation (Type D):
// https://github.com/bkbilly/tpms_ble/blob/1998488160e51e7fe054a83fef0c0bf7f96e4eab/custom_components/tpms_ble/tpms_parser/parser.py
//   sensor MAC   = 5B:52:1B:11:11:11
// ==================================================

constexpr uint16_t TPMS_MANUFACTURER_ID =
    0x00AC;

constexpr std::size_t MIN_TPMS_PAYLOAD_LENGTH =
    15;

constexpr uint32_t REPUBLISH_INTERVAL_MS =
    5000;

constexpr uint32_t SCAN_RETRY_INTERVAL_MS =
    1000;


// ==================================================
// Known sensors
//
// Wheel position is intentionally NOT assigned yet.
// First, verify all four sensors on the ESP32.
// ==================================================

const uint8_t KNOWN_SENSOR_MACS[
    TPMS_SENSOR_COUNT
][6] = {
    {0x5B, 0xB9, 0x33, 0x11, 0x11, 0x11},
    {0x5B, 0x52, 0x1B, 0x11, 0x11, 0x11},
    {0x5B, 0x54, 0x62, 0x11, 0x11, 0x11},
    {0x5B, 0xE0, 0x2B, 0x11, 0x11, 0x11},
};


// ==================================================
// Scan state
// ==================================================

NimBLEScan *bleScan =
    nullptr;

bool scanRequested =
    false;

uint32_t lastScanStartAttempt =
    0;


// ==================================================
// BLE callback -> main-loop queue
// ==================================================

constexpr std::size_t READING_QUEUE_SIZE =
    16;

TpmsReading readingQueue[
    READING_QUEUE_SIZE
];

std::size_t queueHead =
    0;

std::size_t queueTail =
    0;

portMUX_TYPE queueMux =
    portMUX_INITIALIZER_UNLOCKED;


// ==================================================
// Temporary debug counters
// ==================================================

portMUX_TYPE debugMux =
    portMUX_INITIALIZER_UNLOCKED;

volatile uint32_t debugAdvertisementCount =
    0;

volatile uint32_t debugManufacturerDataCount =
    0;

volatile uint32_t debugManufacturer00AcCount =
    0;

volatile uint32_t debugKnownSensorCount =
    0;

volatile int debugLastRssi =
    0;

volatile uint32_t debugLastAdvertisementAtMs =
    0;


// ==================================================
// Duplicate suppression
//
// TPMS advertises repeatedly.
// Publish immediately when pressure/temp changes,
// otherwise once every 5 seconds for reception proof.
// ==================================================

bool sensorSeen[
    TPMS_SENSOR_COUNT
] = {};

uint16_t lastPressureRaw[
    TPMS_SENSOR_COUNT
] = {};

uint8_t lastTemperatureRaw[
    TPMS_SENSOR_COUNT
] = {};

uint32_t lastPublishedAt[
    TPMS_SENSOR_COUNT
] = {};


// ==================================================
// Helpers
// ==================================================

int findSensorIndex(
    const uint8_t mac[6])
{
    for (uint8_t i = 0;
         i < TPMS_SENSOR_COUNT;
         ++i) {

        if (std::memcmp(
                mac,
                KNOWN_SENSOR_MACS[i],
                6
            ) == 0) {

            return i;
        }
    }

    return -1;
}


void formatMac(
    const uint8_t mac[6],
    char *output,
    std::size_t outputSize)
{
    if (output == nullptr ||
        outputSize == 0) {

        return;
    }

    std::snprintf(
        output,
        outputSize,
        "%02X:%02X:%02X:%02X:%02X:%02X",
        mac[0],
        mac[1],
        mac[2],
        mac[3],
        mac[4],
        mac[5]
    );
}


void pushReading(
    const TpmsReading &reading)
{
    portENTER_CRITICAL(
        &queueMux
    );

    const std::size_t nextHead =
        (queueHead + 1) %
        READING_QUEUE_SIZE;

    // Queue full:
    // discard oldest reading and keep newest data.
    if (nextHead ==
        queueTail) {

        queueTail =
            (queueTail + 1) %
            READING_QUEUE_SIZE;
    }

    readingQueue[
        queueHead
    ] = reading;

    queueHead =
        nextHead;

    portEXIT_CRITICAL(
        &queueMux
    );
}


bool decodeAdvertisement(
    const NimBLEAdvertisedDevice *device,
    const std::string &manufacturerData,
    TpmsReading &reading)
{
    if (device == nullptr ||
        manufacturerData.size() <
            (2 + MIN_TPMS_PAYLOAD_LENGTH)) {

        return false;
    }

    const auto *manufacturerBytes =
        reinterpret_cast<const uint8_t *>(
            manufacturerData.data()
        );

    // BLE Manufacturer Specific Data stores the
    // 16-bit company/manufacturer ID little-endian.
    const uint16_t manufacturerId =
        static_cast<uint16_t>(
            manufacturerBytes[0]
        ) |
        (
            static_cast<uint16_t>(
                manufacturerBytes[1]
            ) << 8
        );

    if (manufacturerId !=
        TPMS_MANUFACTURER_ID) {

        return false;
    }

    const uint8_t *payload =
        manufacturerBytes + 2;

    const std::size_t payloadLength =
        manufacturerData.size() - 2;

    if (payloadLength <
        MIN_TPMS_PAYLOAD_LENGTH) {

        return false;
    }


    // --------------------------------------------------
    // MAC is stored reversed in the last six payload bytes
    // --------------------------------------------------

    uint8_t sensorMac[6];

    const uint8_t *encodedMac =
        payload +
        payloadLength -
        6;

    for (std::size_t i = 0;
         i < 6;
         ++i) {

        sensorMac[i] =
            encodedMac[5 - i];
    }

    const int sensorIndex =
        findSensorIndex(
            sensorMac
        );

    if (sensorIndex < 0) {

        // Manufacturer 0x00AC but not one of our 4 sensors
        return false;
    }


    // --------------------------------------------------
    // Pressure / temperature
    // --------------------------------------------------

    // Wicarlink / LYTPMS Type D uses kPa counts, not half-PSI.
    // Unknown high-byte encodings are rejected rather than guessed.
    if (payload[6] > 1) {
        return false;
    }

    const uint16_t pressureRaw =
        static_cast<uint16_t>(payload[1]) +
        (payload[6] == 1 ? 256U : 0U);

    const uint8_t temperatureRaw =
        payload[2];

    const float pressureBar =
        static_cast<float>(pressureRaw) * 0.03144f;

    const float pressurePsi =
        pressureBar / 0.0689475729f;

    const float temperatureC =
        static_cast<float>(static_cast<int>(temperatureRaw) - 55);


    // --------------------------------------------------
    // Suppress excessive duplicate advertisements
    // --------------------------------------------------

    const uint32_t now =
        millis();

    const bool changed =
        !sensorSeen[sensorIndex] ||
        pressureRaw !=
            lastPressureRaw[sensorIndex] ||
        temperatureRaw !=
            lastTemperatureRaw[sensorIndex];

    const bool periodic =
        !sensorSeen[sensorIndex] ||
        (
            now -
            lastPublishedAt[sensorIndex] >=
            REPUBLISH_INTERVAL_MS
        );

    if (!changed &&
        !periodic) {

        return false;
    }

    sensorSeen[sensorIndex] =
        true;

    lastPressureRaw[sensorIndex] =
        pressureRaw;

    lastTemperatureRaw[sensorIndex] =
        temperatureRaw;

    lastPublishedAt[sensorIndex] =
        now;


    // --------------------------------------------------
    // Result
    // --------------------------------------------------

    reading =
        TpmsReading{};

    reading.sensorIndex =
        static_cast<uint8_t>(
            sensorIndex
        );

    std::snprintf(
        reading.sensorId,
        sizeof(reading.sensorId),
        "%s",
        TPMS_SENSOR_IDS[sensorIndex]
    );

    formatMac(
        sensorMac,
        reading.mac,
        sizeof(reading.mac)
    );

    reading.pressureBar =
        pressureBar;

    reading.pressurePsi =
        pressurePsi;

    reading.temperatureC =
        temperatureC;

    // Keep the public raw field as the original low byte; the full packet
    // retains byte[6]. Duplicate suppression above uses the full 9-bit count.
    reading.pressureRaw =
        payload[1];

    reading.temperatureRaw =
        temperatureRaw;

    reading.rssi =
        device->getRSSI();

    const std::size_t copyLength =
        std::min(
            payloadLength,
            sizeof(reading.payload)
        );

    std::memcpy(
        reading.payload,
        payload,
        copyLength
    );

    reading.payloadLength =
        static_cast<uint8_t>(
            copyLength
        );

    reading.receivedAtMs =
        now;

    return true;
}


// ==================================================
// Scan callback
// ==================================================

class TpmsScanCallbacks :
    public NimBLEScanCallbacks
{
    void onResult(
        const NimBLEAdvertisedDevice *device) override
    {
        if (device == nullptr) {
            return;
        }

        portENTER_CRITICAL(
            &debugMux
        );

        ++debugAdvertisementCount;

        debugLastRssi =
            device->getRSSI();

        debugLastAdvertisementAtMs =
            millis();

        portEXIT_CRITICAL(
            &debugMux
        );


        if (!device->haveManufacturerData()) {
            return;
        }

        portENTER_CRITICAL(
            &debugMux
        );

        ++debugManufacturerDataCount;

        portEXIT_CRITICAL(
            &debugMux
        );


        const uint8_t count =
            device->getManufacturerDataCount();

        for (uint8_t i = 0;
             i < count;
             ++i) {

            const std::string manufacturerData =
                device->getManufacturerData(
                    i
                );

            if (manufacturerData.size() >= 2) {

                const auto *bytes =
                    reinterpret_cast<const uint8_t *>(
                        manufacturerData.data()
                    );

                const uint16_t manufacturerId =
                    static_cast<uint16_t>(
                        bytes[0]
                    ) |
                    (
                        static_cast<uint16_t>(
                            bytes[1]
                        ) << 8
                    );

                if (manufacturerId ==
                    TPMS_MANUFACTURER_ID) {

                    portENTER_CRITICAL(
                        &debugMux
                    );

                    ++debugManufacturer00AcCount;

                    portEXIT_CRITICAL(
                        &debugMux
                    );
                }
            }


            TpmsReading reading;

            if (decodeAdvertisement(
                    device,
                    manufacturerData,
                    reading)) {

                portENTER_CRITICAL(
                    &debugMux
                );

                ++debugKnownSensorCount;

                portEXIT_CRITICAL(
                    &debugMux
                );

                // Callback does not touch Serial/LVGL.
                pushReading(
                    reading
                );

                return;
            }
        }
    }

    void onScanEnd(
        const NimBLEScanResults &results,
        int reason) override
    {
        (void)results;
        (void)reason;

        // Continuous scan should normally not end.
        // tpmsBleLoop() will restart it when requested.
    }
};

TpmsScanCallbacks
    tpmsScanCallbacks;


// ==================================================
// Start helper
// ==================================================

bool startTpmsScan()
{
    if (bleScan == nullptr) {
        return false;
    }

    if (bleScan->isScanning()) {
        return true;
    }

    // TPMSのManufacturer DataがScan Response側に載る可能性があるため、
    // passive scanではなくactive scanを使う。
    // Windows/Bleakで取得できてESP32のpassive scanでは取得できない場合、
    // ここが重要な差になる。
    bleScan->setScanCallbacks(
        &tpmsScanCallbacks,
        true    // receive duplicate advertisements
    );

    bleScan->setActiveScan(
        true
    );

    bleScan->setInterval(
        100
    );

    bleScan->setWindow(
        80
    );

    // Callback-only mode: never retain every advertiser seen during a drive.
    // Pending active-scan responses can still live until the response timeout.
    bleScan->setMaxResults(0);

    bleScan->clearResults();

    lastScanStartAttempt =
        millis();

    // 0 = scan forever
    return bleScan->start(
        0,
        false,
        true
    );
}

} // namespace


// ==================================================
// Public API
// ==================================================

bool tpmsBleBegin()
{
    bleScan =
        NimBLEDevice::getScan();

    if (bleScan == nullptr) {
        return false;
    }

    scanRequested =
        true;

    return startTpmsScan();
}


void tpmsBlePause()
{
    scanRequested =
        false;

    if (bleScan != nullptr &&
        bleScan->isScanning()) {

        bleScan->stop();
    }
}


bool tpmsBleResume()
{
    scanRequested =
        true;

    return startTpmsScan();
}


void tpmsBleLoop()
{
    if (!scanRequested ||
        bleScan == nullptr ||
        bleScan->isScanning()) {

        return;
    }

    const uint32_t now =
        millis();

    if (now -
        lastScanStartAttempt <
        SCAN_RETRY_INTERVAL_MS) {

        return;
    }

    startTpmsScan();
}


bool tpmsBleConsumeReading(
    TpmsReading &reading)
{
    bool available =
        false;

    portENTER_CRITICAL(
        &queueMux
    );

    if (queueTail !=
        queueHead) {

        reading =
            readingQueue[
                queueTail
            ];

        queueTail =
            (queueTail + 1) %
            READING_QUEUE_SIZE;

        available =
            true;
    }

    portEXIT_CRITICAL(
        &queueMux
    );

    return available;
}



// ==================================================
// Temporary debug API
// ==================================================

void tpmsBleGetDebugStats(
    TpmsBleDebugStats &stats)
{
    portENTER_CRITICAL(
        &debugMux
    );

    stats.advertisementCount =
        debugAdvertisementCount;

    stats.manufacturerDataCount =
        debugManufacturerDataCount;

    stats.manufacturer00AcCount =
        debugManufacturer00AcCount;

    stats.knownSensorCount =
        debugKnownSensorCount;

    stats.lastRssi =
        debugLastRssi;

    stats.lastAdvertisementAtMs =
        debugLastAdvertisementAtMs;

    portEXIT_CRITICAL(
        &debugMux
    );

    stats.scanning =
        (
            bleScan != nullptr &&
            bleScan->isScanning()
        );
}
