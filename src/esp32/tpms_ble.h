#pragma once

#include <cstddef>
#include <cstdint>

struct TpmsReading
{
    // 0..3: known sensor index
    uint8_t sensorIndex;

    // Printed ID such as "5BB933"
    char sensorId[7];

    // Full sensor MAC reconstructed from TPMS payload
    char mac[18];

    float pressureBar;
    float pressurePsi;
    float temperatureC;

    uint8_t pressureRaw;
    uint8_t temperatureRaw;

    int rssi;

    uint8_t payload[24];
    uint8_t payloadLength;

    uint32_t receivedAtMs;
};

// NimBLEDevice::init() is owned by racebox_ble.
// Call raceboxBleBegin() before tpmsBleBegin().
bool tpmsBleBegin();

// Pause continuous TPMS scanning while RaceBox owns BLE scanning.
void tpmsBlePause();

// Resume continuous TPMS scanning.
// If the controller is temporarily busy, tpmsBleLoop() retries later.
bool tpmsBleResume();

// Keeps the continuous scanner alive and retries after temporary failures.
void tpmsBleLoop();

// Consume one decoded reading.
// BLE callbacks never touch LVGL or Serial directly.
bool tpmsBleConsumeReading(TpmsReading &reading);


// ==================================================
// Temporary debug information
// ==================================================

struct TpmsBleDebugStats
{
    bool scanning;

    uint32_t advertisementCount;
    uint32_t manufacturerDataCount;
    uint32_t manufacturer00AcCount;
    uint32_t knownSensorCount;

    int lastRssi;
    uint32_t lastAdvertisementAtMs;
};

void tpmsBleGetDebugStats(
    TpmsBleDebugStats &stats
);
