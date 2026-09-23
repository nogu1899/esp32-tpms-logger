#pragma once

#include <cstdint>
#include <ctime>

// ==================================================
// RMC
// ==================================================

struct NmeaRmcData
{
    std::tm utc{};

    // Fractional part of the RMC UTC time field (0..999 ms).
    // Example: 123456.789 -> 789
    uint16_t millisecond = 0;

    bool navigationValid = false;
};

// Parse one complete NMEA RMC sentence.
// Accepts any talker ID, e.g. $GPRMC / $GNRMC / $GLRMC.
//
// true:
//   syntax, date/time and checksum (when present) are valid.
//   navigationValid reports RMC status A/V.
//
// false:
//   not RMC, malformed sentence/date/time, or checksum failure.
bool nmeaParseRmc(
    const char *sentence,
    NmeaRmcData &result
);

// Convert a UTC tm by a whole-hour offset.
// Handles month/year rollover and leap years.
bool nmeaAddHours(
    const std::tm &source,
    int offsetHours,
    std::tm &result
);
