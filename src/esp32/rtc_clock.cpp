#include "rtc_clock.h"

#include <Wire.h>
#include "SensorPCF85063.hpp"

#include "app_config.h"

namespace {

SensorPCF85063 rtc;
bool ready = false;

} // namespace

bool rtcClockBegin()
{
    // Wire.begin() は main.cpp で先に実行しておく
    ready = rtc.begin(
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

bool rtcClockRead(std::tm &timeInfo)
{
    if (!ready) {
        return false;
    }

    rtc.getDateTime(
        &timeInfo
    );

    return true;
}
