#include "debug_logger.h"

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <Preferences.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cerrno>
#include <unistd.h>

#include "data_logger.h"
#include "rtc_clock.h"

namespace {
constexpr char DIRECTORY[] = "/TPMS/DEBUG";
constexpr uint32_t FLUSH_INTERVAL_MS = 2000;
constexpr size_t MAX_FILE_BYTES = 4U * 1024U * 1024U;

Preferences preferences;
FILE *debugFile = nullptr;
char stdioBuffer[512];
bool needsRemount = false;
bool preferenceReady = false;
bool requested = true;
bool failed = false;
int bootReason = 0;
char bootReasonText[32] = "UNKNOWN";
uint32_t oldStage = UINT32_MAX;
uint32_t oldUptimeMs = 0;
uint32_t lastFlushMs = 0;
size_t fileBytes = 0;
char path[96] = "";
char errorText[96] = "";
// Fixed buffers, used only by the main loop. No growing String/vector/log queue.
char lineBuffer[768];

void fail(const char *message)
{
    snprintf(errorText, sizeof(errorText), "%s", message);
    failed = true;
    needsRemount = true;
    // Preserve the first failure; stop retries from the regular loop.
    if (debugFile) { std::fclose(debugFile); debugFile = nullptr; }
    Serial.printf("[DEBUG SD] ERROR: %s\n", errorText);
}

bool append(const char *message)
{
    if (!debugFile) return false;
    const int n = snprintf(lineBuffer, sizeof(lineBuffer), "up_ms=%lu %s",
                           static_cast<unsigned long>(millis()), message);
    if (n < 0 || static_cast<size_t>(n) >= sizeof(lineBuffer) - 1) {
        fail("diagnostic line too long");
        return false;
    }
    size_t length = static_cast<size_t>(n);
    while (length && (lineBuffer[length-1] == '\n' || lineBuffer[length-1] == '\r')) --length;
    lineBuffer[length++] = '\n';
    if (std::fwrite(lineBuffer, 1, length, debugFile) != length || std::ferror(debugFile)) {
        fail("diagnostic short write (card full or storage error)");
        return false;
    }
    fileBytes += length;
    return true;
}

bool openFile(const char *previousPath)
{
    char prefix[64];
    std::tm local{};
    const bool dated = rtcClockRead(local) && local.tm_year >= 100 && local.tm_year <= 199 &&
                       local.tm_mon >= 0 && local.tm_mon <= 11 &&
                       local.tm_mday >= 1 && local.tm_mday <= 31;
    if (dated) {
        snprintf(prefix, sizeof(prefix), "%s/DBG_%04d%02d%02d_%02d%02d%02d",
                 DIRECTORY, local.tm_year+1900, local.tm_mon+1, local.tm_mday,
                 local.tm_hour, local.tm_min, local.tm_sec);
    } else {
        snprintf(prefix, sizeof(prefix), "%s/DBG_UNTIMED", DIRECTORY);
    }
    bool found = false;
    for (unsigned suffix=0; suffix<10000; ++suffix) {
        snprintf(path, sizeof(path), "%s_%04u.log", prefix, suffix);
        if (!SD_MMC.exists(path)) { found = true; break; }
    }
    if (!found) { fail("no unused diagnostic filename"); return false; }
    char vfsPath[sizeof(path) + 8];
    snprintf(vfsPath, sizeof(vfsPath), "/sdmmc%s", path);
    errno = 0;
    debugFile = std::fopen(vfsPath, "w");
    if (!debugFile) {
        char detail[96];
        snprintf(detail, sizeof(detail), "cannot open diagnostic file errno=%d", errno);
        fail(detail);
        return false;
    }
    if (std::setvbuf(debugFile, stdioBuffer, _IOFBF, sizeof(stdioBuffer)) != 0) {
        fail("cannot configure diagnostic file buffer");
        return false;
    }
    fileBytes = 0;
    char header[320];
    snprintf(header, sizeof(header),
             "[DIAG BOOT] fw=tpms-field-diag-v2 reset=%d (%s) prev_stage=%lu prev_ms=%lu "
             "note=boot_metadata_replayed_on_enable_or_rotation",
             bootReason, bootReasonText, static_cast<unsigned long>(oldStage),
             static_cast<unsigned long>(oldUptimeMs));
    if (!append(header)) return false;
    snprintf(header, sizeof(header), "[DEBUG SD] OPEN path=%s previous=%s rtc_valid=%d",
             path, previousPath ? previousPath : "none", dated);
    if (!append(header)) return false;
    if (dated) {
        snprintf(header, sizeof(header), "[TIME] RTC_JST=%04d-%02d-%02d %02d:%02d:%02d",
                 local.tm_year+1900, local.tm_mon+1, local.tm_mday,
                 local.tm_hour, local.tm_min, local.tm_sec);
        if (!append(header)) return false;
    }
    lastFlushMs = millis();
    debugLoggerFlush();
    if (failed) return false;
    needsRemount = false;
    Serial.printf("[DEBUG SD] saving (sync verified): %s\n", path);
    return true;
}

bool start()
{
    failed = false;
    errorText[0] = '\0';
    if (needsRemount) {
        if (dataLoggerIsRecording()) {
            fail("stop CSV recording before retrying diagnostic SD");
            return false;
        }
        // A removed/failed card can leave the old mount looking valid.
        // Remount only on an explicit retry, never while CSV is active.
        SD_MMC.end();
    }
    if (!dataLoggerBegin()) {
        fail(dataLoggerLastError());
        return false;
    }
    if (!SD_MMC.exists(DIRECTORY) && !SD_MMC.mkdir(DIRECTORY)) {
        fail("cannot create /TPMS/DEBUG");
        return false;
    }
    return openFile(nullptr);
}
} // namespace

void debugLoggerBegin(int resetReason, const char *resetText,
                      uint32_t previousStage, uint32_t previousUptimeMs)
{
    bootReason = resetReason;
    snprintf(bootReasonText, sizeof(bootReasonText), "%s", resetText ? resetText : "UNKNOWN");
    oldStage = previousStage;
    oldUptimeMs = previousUptimeMs;
    preferenceReady = preferences.begin("tpmsdiag", false);
    if (!preferenceReady) Serial.println("[DEBUG SD] preference unavailable; default ON this boot");
    requested = preferenceReady ? preferences.getBool("enabled", true) : true;
    if (requested) start();
}

bool debugLoggerSetEnabled(bool enabled)
{
    if (enabled == requested && (debugFile || !enabled)) return true;
    if (!enabled && debugFile) {
        append("[DEBUG SD] OFF (user request)");
        debugLoggerFlush();
        if (debugFile) {
            FILE *closing = debugFile;
            debugFile = nullptr;
            if (std::fclose(closing) != 0) {
                Serial.printf("[DEBUG SD] diagnostic close failed errno=%d\n", errno);
                needsRemount = true;
            }
        }
    }
    requested = enabled;
    if (preferenceReady && preferences.putBool("enabled", enabled) != 1) {
        Serial.println("[DEBUG SD] could not persist preference; runtime state still changed");
    }
    if (!enabled) {
        failed = false;
        errorText[0] = '\0';
        return true;
    }
    return start();
}

bool debugLoggerIsEnabled() { return requested; }
bool debugLoggerIsActive() { return requested && !failed && static_cast<bool>(debugFile); }
bool debugLoggerHasError() { return requested && failed; }
const char *debugLoggerCurrentPath() { return path; }
const char *debugLoggerLastError() { return errorText; }

void debugLoggerWrite(const char *message)
{
    if (!debugLoggerIsActive() || message == nullptr || !*message) return;
    if (fileBytes + strlen(message) + 40 > MAX_FILE_BYTES) {
        char previous[sizeof(path)];
        snprintf(previous, sizeof(previous), "%s", path);
        if (!append("[DEBUG SD] ROTATE at 4 MiB")) return;
        debugLoggerFlush();
        if (failed) return;
        if (debugFile) {
            FILE *closing = debugFile;
            debugFile = nullptr;
            if (std::fclose(closing) != 0) {
                fail("diagnostic close failed during rotation");
                return;
            }
        }
        if (!openFile(previous)) return;
    }
    append(message);
}

void debugLoggerFlush()
{
    if (!debugLoggerIsActive()) return;
    errno = 0;
    // Arduino File::flush discards these return values. Use stdio/VFS directly
    // so a buffered fwrite success cannot masquerade as durable SD success.
    const int flushResult = std::fflush(debugFile);
    const bool streamError = std::ferror(debugFile) != 0;
    const int syncResult = (flushResult == 0 && !streamError)
        ? ::fsync(::fileno(debugFile)) : -1;
    if (flushResult != 0 || streamError || syncResult != 0) {
        char detail[96];
        snprintf(detail, sizeof(detail), "diagnostic sync failed fflush=%d fsync=%d errno=%d",
                 flushResult, syncResult, errno);
        fail(detail);
        return;
    }
    lastFlushMs = millis();
}

void debugLoggerLoop()
{
    if (debugLoggerIsActive() && millis() - lastFlushMs >= FLUSH_INTERVAL_MS) {
        debugLoggerFlush();
    }
}
