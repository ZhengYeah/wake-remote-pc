#pragma once

#include <string>
#include "wake_core.h"

namespace wakepc {
// Config and identifiers are immutable after app_main starts the services.
const Config& appConfig();
const char* appDeviceId();
const char* appCsrfToken();
bool appStorageReady();
bool restartScheduled();
bool enqueueWake(bool fromMqtt, WakeResult& error);
// Serialize NVS writes against starting a USB sequence. 
// Call endSettingsChange on failure, or scheduleRestart after a successful save/reset.
bool beginSettingsChange();
void endSettingsChange();
bool scheduleRestart(bool waitForButtonRelease = false);
std::string lastWakeText();
}
