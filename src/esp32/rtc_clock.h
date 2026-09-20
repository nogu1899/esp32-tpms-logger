#pragma once

#include <ctime>

// PCF85063
bool rtcClockBegin();
bool rtcClockIsReady();

bool rtcClockRead(
    std::tm &timeInfo
);

// JST等、すでにローカル時刻へ変換済みの値を書き込む
bool rtcClockSet(
    const std::tm &timeInfo
);
