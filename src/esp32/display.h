#pragma once

#include <ctime>

// LCD / Touch / LVGL / SquareLine UI
bool displayBegin();
void displayLoop();

void displaySetStatus(const char *text);
void displaySetDateTime(const std::tm &timeInfo);

// SYNCボタンが押されたら true を1回だけ返す
bool displayConsumeSyncRequest();
