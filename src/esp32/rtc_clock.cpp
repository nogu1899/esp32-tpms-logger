#include "rtc_clock.h"

#include <Wire.h>

#include "SensorPCF85063.hpp"

#include "app_config.h"

namespace {

SensorPCF85063 rtc;
bool ready = false;

bool isValidDateTime(
    const std::tm &timeInfo)
{
    const int year =
        timeInfo.tm_year + 1900;

    const int month =
        timeInfo.tm_mon + 1;

    if (year < 2000 ||
        year > 2099) {
        return false;
    }

    if (month < 1 ||
        month > 12) {
        return false;
    }

    if (timeInfo.tm_mday < 1 ||
        timeInfo.tm_mday > 31) {
        return false;
    }

    if (timeInfo.tm_hour < 0 ||
        timeInfo.tm_hour > 23) {
        return false;
    }

    if (timeInfo.tm_min < 0 ||
        timeInfo.tm_min > 59) {
        return false;
    }

    if (timeInfo.tm_sec < 0 ||
        timeInfo.tm_sec > 59) {
        return false;
    }

    return true;
}

} // namespace

bool rtcClockBegin()
{
    // Wire.begin() は main.cpp で実行済み
    ready =
        rtc.begin(
            Wire,
            I2C_SDA,
            I2C_SCL
        );

    return ready;
}

bool rtcClockIsReady()
{
    return ready;
}

bool rtcClockRead(
    std::tm &timeInfo)
{
    if (!ready) {
        return false;
    }

    rtc.getDateTime(
        &timeInfo
    );

    return true;
}

bool rtcClockSet(
    const std::tm &timeInfo)
{
    if (!ready ||
        !isValidDateTime(timeInfo)) {

        return false;
    }

    const uint16_t year =
        static_cast<uint16_t>(
            timeInfo.tm_year + 1900
        );

    const uint8_t month =
        static_cast<uint8_t>(
            timeInfo.tm_mon + 1
        );

    const uint8_t day =
        static_cast<uint8_t>(
            timeInfo.tm_mday
        );

    const uint8_t hour =
        static_cast<uint8_t>(
            timeInfo.tm_hour
        );

    const uint8_t minute =
        static_cast<uint8_t>(
            timeInfo.tm_min
        );

    const uint8_t second =
        static_cast<uint8_t>(
            timeInfo.tm_sec
        );

    // SensorLib 0.4.1 の SensorRTC API
    rtc.setDateTime(
        year,
        month,
        day,
        hour,
        minute,
        second
    );

    return true;
}
