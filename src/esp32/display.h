#pragma once

#include <ctime>
#include <cstdint>

// LCD / Touch / LVGL / SquareLine UI
bool displayBegin();
void displayLoop();

void displaySetStatus(const char *text);
void displaySetDateTime(const std::tm &timeInfo);

// TPMSセンサー表示。
// sensorIndexは現在は「センサースロット」であり、
// FL/FR/RL/RRの正式割り当てではありません。
// 受信したセンサーIDをパネル見出しに表示して識別します。
void displaySetTpmsReading(
    uint8_t sensorIndex,
    const char *sensorId,
    float pressureBar,
    float temperatureC
);

// SYNCボタンが押されたら true を1回だけ返す
bool displayConsumeSyncRequest();
