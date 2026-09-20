#include "tpms_config.h"

#include <Preferences.h>

namespace {

Preferences preferences;
bool preferencesReady = false;

TpmsAssignments currentAssignments = {
    { TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF, TPMS_SENSOR_OFF }
};

const char *const NVS_KEYS[TPMS_WHEEL_COUNT] = {
    "fl", "fr", "rl", "rr"
};

void setAllOff(TpmsAssignments &assignments)
{
    for (uint8_t i = 0; i < TPMS_WHEEL_COUNT; ++i) {
        assignments.sensorForWheel[i] = TPMS_SENSOR_OFF;
    }
}

void sanitizeAssignments(TpmsAssignments &assignments)
{
    bool used[TPMS_SENSOR_COUNT] = {};

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        uint8_t &sensor = assignments.sensorForWheel[wheel];

        if (sensor == TPMS_SENSOR_OFF) continue;

        if (sensor >= TPMS_SENSOR_COUNT || used[sensor]) {
            sensor = TPMS_SENSOR_OFF;
            continue;
        }

        used[sensor] = true;
    }
}

} // namespace

const char *const TPMS_SENSOR_IDS[TPMS_SENSOR_COUNT] = {
    "5BB933",
    "5B521B",
    "5B5462",
    "5BE02B"
};

bool tpmsConfigBegin()
{
    setAllOff(currentAssignments);

    preferencesReady = preferences.begin("tpmscfg", false);
    if (!preferencesReady) return false;

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        currentAssignments.sensorForWheel[wheel] =
            preferences.getUChar(NVS_KEYS[wheel], TPMS_SENSOR_OFF);
    }

    sanitizeAssignments(currentAssignments);
    return true;
}

const TpmsAssignments &tpmsConfigGetAssignments()
{
    return currentAssignments;
}

bool tpmsConfigIsValid(const TpmsAssignments &assignments)
{
    bool used[TPMS_SENSOR_COUNT] = {};

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        const uint8_t sensor = assignments.sensorForWheel[wheel];

        if (sensor == TPMS_SENSOR_OFF) continue;
        if (sensor >= TPMS_SENSOR_COUNT) return false;
        if (used[sensor]) return false;
        used[sensor] = true;
    }

    return true;
}

bool tpmsConfigSaveAssignments(const TpmsAssignments &assignments)
{
    if (!preferencesReady || !tpmsConfigIsValid(assignments)) return false;

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        const size_t written = preferences.putUChar(
            NVS_KEYS[wheel], assignments.sensorForWheel[wheel]);
        if (written != sizeof(uint8_t)) return false;
    }

    currentAssignments = assignments;
    return true;
}

int8_t tpmsConfigFindWheelForSensor(uint8_t sensorIndex)
{
    if (sensorIndex >= TPMS_SENSOR_COUNT) return -1;

    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        if (currentAssignments.sensorForWheel[wheel] == sensorIndex) {
            return static_cast<int8_t>(wheel);
        }
    }

    return -1;
}
