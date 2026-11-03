#pragma once

#include <cstdint>

// Main-loop only: no SD, Preferences or Serial operations in BLE/ISR/panic callbacks.
// The preference defaults to ON, and survives reboot. A new file is used per enable/boot.
void debugLoggerBegin(int resetReason, const char *resetText,
                      uint32_t previousStage, uint32_t previousUptimeMs);
bool debugLoggerSetEnabled(bool enabled);
bool debugLoggerIsEnabled();
bool debugLoggerIsActive();
bool debugLoggerHasError();
const char *debugLoggerCurrentPath();
const char *debugLoggerLastError();
// One bounded application log line; a trailing CR/LF is optional.
void debugLoggerWrite(const char *message);
void debugLoggerFlush();
void debugLoggerLoop();
