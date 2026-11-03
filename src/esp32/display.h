#pragma once

#include <ctime>
#include <cstdint>

#include "tpms_config.h"

enum class DisplayRecordButtonState : uint8_t
{
    Start,
    Syncing,
    Stop
};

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

// Prevent changing wheel/sensor assignments while a recording start or
// recording itself is in progress.
void displaySetTpmsSettingsEnabled(bool enabled);

void displaySetRecordButtonState(
    DisplayRecordButtonState state
);

bool displayConsumeTpmsSettingsSave(TpmsAssignments &assignments);
bool displayConsumeRecordButtonRequest();



// Requests are consumed in main loop, keeping SD/NVS writes outside LVGL callbacks.
bool displayConsumeDebugLogToggleRequest();
void displaySetDebugLogState(bool active, bool error);
