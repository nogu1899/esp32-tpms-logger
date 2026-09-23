#pragma once

#include <cstdint>
#include <ctime>

// Mount / prepare the onboard microSD card.
// Safe to call repeatedly; a later call retries after a missing-card error.
bool dataLoggerBegin();

// Start a new CSV file.
//
// syncUtc + syncMillisecond are the GPS time carried by the valid RaceBox
// RMC sentence. syncMonotonicMs is millis() captured when that RMC was
// accepted. Together they form the high-resolution Unix-time anchor used
// for RaceChrono alignment.
//
// fileLocalTime is used only for the human-readable filename.
bool dataLoggerStart(
    const std::tm &syncUtc,
    uint16_t syncMillisecond,
    uint32_t syncMonotonicMs,
    const std::tm &fileLocalTime
);

void dataLoggerStop();

bool dataLoggerIsRecording();

// Feed the latest decoded sample for an assigned wheel (0=FL, 1=FR,
// 2=RL, 3=RR). Calls while not recording are ignored.
void dataLoggerUpdateTpmsReading(
    uint8_t wheelIndex,
    float pressureBar,
    float temperatureC,
    int rssi,
    uint32_t receivedAtMs
);

// Write due 5 Hz samples and periodic flushes.
// Returns false only when an active recording encounters a write error.
bool dataLoggerLoop();

const char *dataLoggerCurrentPath();
const char *dataLoggerLastError();
