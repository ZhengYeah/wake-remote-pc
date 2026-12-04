#pragma once

#include <ArduinoJson.h>
#include <Preferences.h>
#include <string>

#include "wake_core.h"

namespace wakepc {
bool loadConfig(Preferences& preferences, Config& config, std::string& error);
bool saveConfig(Preferences& preferences, const Config& config);
void configToJson(const Config& config, JsonObject object, bool includeSecrets);
bool parseConfigUpdate(JsonObjectConst object, const Config& previous,
                       Config& output, std::string& error);
std::string makeRandomHex(size_t bytes);
}  // namespace wakepc

