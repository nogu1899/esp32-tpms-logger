#pragma once

#include <cstdint>

constexpr uint8_t TPMS_WHEEL_COUNT = 4;
constexpr uint8_t TPMS_SENSOR_COUNT = 4;
constexpr uint8_t TPMS_SENSOR_OFF = 0xFF;

enum TpmsWheel : uint8_t
{
    TPMS_WHEEL_FL = 0,
    TPMS_WHEEL_FR = 1,
    TPMS_WHEEL_RL = 2,
    TPMS_WHEEL_RR = 3
};

struct TpmsAssignments
{
    uint8_t sensorForWheel[TPMS_WHEEL_COUNT];
};

extern const char *const TPMS_SENSOR_IDS[TPMS_SENSOR_COUNT];

bool tpmsConfigBegin();
const TpmsAssignments &tpmsConfigGetAssignments();
bool tpmsConfigSaveAssignments(const TpmsAssignments &assignments);
int8_t tpmsConfigFindWheelForSensor(uint8_t sensorIndex);
bool tpmsConfigIsValid(const TpmsAssignments &assignments);
