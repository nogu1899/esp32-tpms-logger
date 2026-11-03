#include "data_logger.h"

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>

#include <cstdint>
#include <cstdio>

#include "app_config.h"
#include "tpms_config.h"

namespace {

constexpr char LOG_DIRECTORY[] =
    "/TPMS";

struct WheelSample
{
    bool valid = false;
    float pressureBar = 0.0F;
    float temperatureC = 0.0F;
    int rssi = 0;
    uint32_t receivedAtMs = 0;
};

bool storageMounted = false;
bool recording = false;

File logFile;

WheelSample wheelSamples[TPMS_WHEEL_COUNT];

char currentPath[64] = "";
char lastError[96] = "";

int64_t anchorUnixMs = 0;
uint32_t anchorMonotonicMs = 0;
uint32_t recordingStartedAtMs = 0;
uint32_t nextSampleAtMs = 0;
uint32_t lastFlushAtMs = 0;

void setError(const char *text)
{
    snprintf(
        lastError,
        sizeof(lastError),
        "%s",
        text != nullptr
            ? text
            : "Unknown error"
    );

    Serial.printf(
        "[LOGGER] ERROR: %s\n",
        lastError
    );
}

void clearError()
{
    lastError[0] = '\0';
}

// Howard Hinnant's civil-date conversion, adapted for the limited date
// range used by this project. Return value is days since 1970-01-01.
int64_t daysFromCivil(
    int year,
    unsigned month,
    unsigned day)
{
    year -=
        month <= 2;

    const int era =
        (year >= 0
            ? year
            : year - 399) / 400;

    const unsigned yearOfEra =
        static_cast<unsigned>(
            year - era * 400
        );

    const unsigned dayOfYear =
        (153 *
            (month +
             (month > 2 ? -3 : 9)) +
         2) / 5 +
        day - 1;

    const unsigned dayOfEra =
        yearOfEra * 365 +
        yearOfEra / 4 -
        yearOfEra / 100 +
        dayOfYear;

    return
        static_cast<int64_t>(era) * 146097 +
        static_cast<int64_t>(dayOfEra) -
        719468;
}

bool tmToUnixMs(
    const std::tm &utc,
    uint16_t millisecond,
    int64_t &unixMs)
{
    const int year =
        utc.tm_year + 1900;

    const int month =
        utc.tm_mon + 1;

    if (year < 2000 ||
        year > 2099 ||
        month < 1 ||
        month > 12 ||
        utc.tm_mday < 1 ||
        utc.tm_mday > 31 ||
        utc.tm_hour < 0 ||
        utc.tm_hour > 23 ||
        utc.tm_min < 0 ||
        utc.tm_min > 59 ||
        utc.tm_sec < 0 ||
        utc.tm_sec > 59 ||
        millisecond > 999) {

        return false;
    }

    const int64_t days =
        daysFromCivil(
            year,
            static_cast<unsigned>(month),
            static_cast<unsigned>(utc.tm_mday)
        );

    const int64_t seconds =
        days * 86400LL +
        static_cast<int64_t>(utc.tm_hour) * 3600LL +
        static_cast<int64_t>(utc.tm_min) * 60LL +
        static_cast<int64_t>(utc.tm_sec);

    unixMs =
        seconds * 1000LL +
        millisecond;

    return true;
}

bool ensureStorageMounted()
{
    if (storageMounted &&
        SD_MMC.cardType() != CARD_NONE) {

        return true;
    }

    storageMounted = false;

    SD_MMC.setPins(
        SD_MMC_CLK_PIN,
        SD_MMC_CMD_PIN,
        SD_MMC_D0_PIN
    );

    if (!SD_MMC.begin(
            "/sdmmc",
            true,   // 1-bit mode
            false,  // do not format on failure
            20000)) {

        setError(
            "microSD mount failed"
        );

        return false;
    }

    if (SD_MMC.cardType() ==
        CARD_NONE) {

        setError(
            "microSD card not found"
        );

        return false;
    }

    if (!SD_MMC.exists(
            LOG_DIRECTORY)) {

        if (!SD_MMC.mkdir(
                LOG_DIRECTORY)) {

            setError(
                "cannot create /TPMS"
            );

            return false;
        }
    }

    storageMounted = true;

    Serial.printf(
        "[LOGGER] microSD ready, size=%llu MB\n",
        static_cast<unsigned long long>(
            SD_MMC.cardSize() /
            (1024ULL * 1024ULL)
        )
    );

    return true;
}

bool chooseFilePath(
    const std::tm &localTime)
{
    char base[48];

    snprintf(
        base,
        sizeof(base),
        "%s/TPMS_%04d%02d%02d_%02d%02d%02d",
        LOG_DIRECTORY,
        localTime.tm_year + 1900,
        localTime.tm_mon + 1,
        localTime.tm_mday,
        localTime.tm_hour,
        localTime.tm_min,
        localTime.tm_sec
    );

    for (int suffix = 0;
         suffix < 100;
         ++suffix) {

        if (suffix == 0) {
            snprintf(
                currentPath,
                sizeof(currentPath),
                "%s.csv",
                base
            );
        } else {
            snprintf(
                currentPath,
                sizeof(currentPath),
                "%s_%02d.csv",
                base,
                suffix
            );
        }

        if (!SD_MMC.exists(
                currentPath)) {

            return true;
        }
    }

    setError(
        "too many files with same timestamp"
    );

    currentPath[0] = '\0';

    return false;
}

void resetWheelSamples()
{
    for (uint8_t wheel = 0;
         wheel < TPMS_WHEEL_COUNT;
         ++wheel) {

        wheelSamples[wheel] =
            WheelSample{};
    }
}

bool writeHeader()
{
    static constexpr char header[] =
        "timestamp,elapsed_time,"
        "FL_pressure,FL_temperature,FL_rssi,FL_age_ms,"
        "FR_pressure,FR_temperature,FR_rssi,FR_age_ms,"
        "RL_pressure,RL_temperature,RL_rssi,RL_age_ms,"
        "RR_pressure,RR_temperature,RR_rssi,RR_age_ms\r\n";

    if (logFile.write(reinterpret_cast<const uint8_t *>(header), sizeof(header) - 1)
        != sizeof(header) - 1) {
        setError("CSV header short write");
        return false;
    }
    logFile.flush();

    if (logFile.getWriteError()) {
        setError(
            "CSV header write failed"
        );
        return false;
    }

    return true;
}

bool writeSample(
    uint32_t now)
{
    const uint32_t elapsedFromAnchorMs =
        now - anchorMonotonicMs;

    const int64_t unixMs =
        anchorUnixMs +
        static_cast<int64_t>(
            elapsedFromAnchorMs
        );

    const uint32_t elapsedMs =
        now - recordingStartedAtMs;

    const int64_t unixSeconds =
        unixMs / 1000LL;

    const int64_t unixFractionMs =
        unixMs % 1000LL;

    // One bounded row, one checked write. File::write() can return short
    // without setting Print::getWriteError().
    char row[512];
    int used = snprintf(row, sizeof(row), "%lld.%03lld,%.3f",
                        static_cast<long long>(unixSeconds),
                        static_cast<long long>(unixFractionMs),
                        static_cast<double>(elapsedMs) / 1000.0);
    if (used < 0 || static_cast<size_t>(used) >= sizeof(row)) {
        setError("CSV row overflow");
        return false;
    }
    for (uint8_t wheel = 0; wheel < TPMS_WHEEL_COUNT; ++wheel) {
        const WheelSample &sample = wheelSamples[wheel];
        const size_t remaining = sizeof(row) - static_cast<size_t>(used);
        const int count = sample.valid
            ? snprintf(row + used, remaining, ",%.4f,%.1f,%d,%lu",
                       static_cast<double>(sample.pressureBar),
                       static_cast<double>(sample.temperatureC), sample.rssi,
                       static_cast<unsigned long>(now - sample.receivedAtMs))
            : snprintf(row + used, remaining, ",,,,");
        if (count < 0 || static_cast<size_t>(count) >= remaining) {
            setError("CSV row overflow");
            return false;
        }
        used += count;
    }
    if (static_cast<size_t>(used) + 2 > sizeof(row)) {
        setError("CSV row overflow");
        return false;
    }
    row[used++] = '\r';
    row[used++] = '\n';
    if (logFile.write(reinterpret_cast<const uint8_t *>(row),
                      static_cast<size_t>(used)) != static_cast<size_t>(used)) {
        setError("CSV short write");
        return false;
    }

    return true;
}

} // namespace

bool dataLoggerBegin()
{
    clearError();

    return
        ensureStorageMounted();
}

bool dataLoggerStart(
    const std::tm &syncUtc,
    uint16_t syncMillisecond,
    uint32_t syncMonotonicMs,
    const std::tm &fileLocalTime)
{
    clearError();

    if (recording) {
        setError(
            "recording already active"
        );
        return false;
    }

    if (!ensureStorageMounted()) {
        return false;
    }

    int64_t unixMs = 0;

    if (!tmToUnixMs(
            syncUtc,
            syncMillisecond,
            unixMs)) {

        setError(
            "invalid GPS time"
        );
        return false;
    }

    if (!chooseFilePath(
            fileLocalTime)) {

        return false;
    }

    logFile =
        SD_MMC.open(
            currentPath,
            FILE_WRITE
        );

    if (!logFile) {
        setError(
            "cannot open CSV file"
        );
        currentPath[0] = '\0';
        return false;
    }

    anchorUnixMs =
        unixMs;

    anchorMonotonicMs =
        syncMonotonicMs;

    recordingStartedAtMs =
        millis();

    nextSampleAtMs =
        recordingStartedAtMs;

    lastFlushAtMs =
        recordingStartedAtMs;

    resetWheelSamples();

    if (!writeHeader()) {
        logFile.close();
        currentPath[0] = '\0';
        return false;
    }

    recording = true;

    Serial.printf(
        "[LOGGER] recording started: %s\n",
        currentPath
    );

    Serial.printf(
        "[LOGGER] GPS anchor UTC=%04d-%02d-%02d %02d:%02d:%02d.%03u, unix_ms=%lld\n",
        syncUtc.tm_year + 1900,
        syncUtc.tm_mon + 1,
        syncUtc.tm_mday,
        syncUtc.tm_hour,
        syncUtc.tm_min,
        syncUtc.tm_sec,
        static_cast<unsigned>(
            syncMillisecond
        ),
        static_cast<long long>(
            anchorUnixMs
        )
    );

    return true;
}

void dataLoggerStop()
{
    if (!recording) {
        return;
    }

    logFile.flush();
    logFile.close();

    recording = false;

    Serial.printf(
        "[LOGGER] recording stopped: %s\n",
        currentPath
    );
}

bool dataLoggerIsRecording()
{
    return recording;
}

void dataLoggerUpdateTpmsReading(
    uint8_t wheelIndex,
    float pressureBar,
    float temperatureC,
    int rssi,
    uint32_t receivedAtMs)
{
    if (!recording ||
        wheelIndex >=
            TPMS_WHEEL_COUNT) {

        return;
    }

    WheelSample &sample =
        wheelSamples[wheelIndex];

    sample.valid = true;
    sample.pressureBar = pressureBar;
    sample.temperatureC = temperatureC;
    sample.rssi = rssi;
    sample.receivedAtMs = receivedAtMs;
}

bool dataLoggerLoop()
{
    if (!recording) {
        return true;
    }

    const uint32_t now =
        millis();

    if (static_cast<int32_t>(
            now - nextSampleAtMs
        ) >= 0) {

        if (!writeSample(
                now)) {

            dataLoggerStop();
            return false;
        }

        nextSampleAtMs +=
            LOG_SAMPLE_INTERVAL_MS;

        // If the main loop was stalled for a long time, do not emit a burst
        // of old rows. Resume from the current time instead.
        if (static_cast<int32_t>(now - nextSampleAtMs) >
            static_cast<int32_t>(LOG_SAMPLE_INTERVAL_MS * 4U)) {

            nextSampleAtMs =
                now + LOG_SAMPLE_INTERVAL_MS;
        }
    }

    if (now - lastFlushAtMs >=
        LOG_FLUSH_INTERVAL_MS) {

        lastFlushAtMs = now;
        logFile.flush();

        if (logFile.getWriteError()) {
            setError(
                "CSV flush failed"
            );
            dataLoggerStop();
            return false;
        }
    }

    return true;
}

const char *dataLoggerCurrentPath()
{
    return currentPath;
}

const char *dataLoggerLastError()
{
    return lastError;
}

