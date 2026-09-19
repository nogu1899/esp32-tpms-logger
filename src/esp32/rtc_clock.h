#pragma once

#include <ctime>

// PCF85063
bool rtcClockBegin();
bool rtcClockIsReady();
bool rtcClockRead(std::tm &timeInfo);
