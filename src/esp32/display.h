#pragma once

#include <ctime>
#include <cstdint>

#include "tpms_config.h"

bool displayBegin();
void displayLoop();

void displaySetStatus(const char *text);
void displaySetDateTime(const std::tm &timeInfo);

void displaySetTpmsAssignments(const TpmsAssignments &assignments);
void displaySetTpmsReading(
    uint8_t wheelIndex,
    float pressureBar,
    float temperatureC
);

bool displayConsumeTpmsSettingsSave(TpmsAssignments &assignments);
bool displayConsumeSyncRequest();
