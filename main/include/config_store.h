#pragma once

#include <cstddef>
#include <string>
#include "cJSON.h"
#include "wake_core.h"

namespace wakepc {
// These calls serialize NVS access. Failed initialization never erases NVS.
bool initConfigStore(std::string& error);
bool configStoreReady();
bool loadConfig(Config& config, std::string& error);
bool saveConfig(const Config& config);
bool resetConfig();

// The caller owns returned cJSON values and must call cJSON_Delete().
cJSON* configToJson(const Config& config, bool includeSecrets);
cJSON* parseBoundedJson(const char* data, size_t length, std::string& error);
bool parseConfigUpdate(const cJSON* object, const Config& previous,
                       Config& output, std::string& error);
std::string makeRandomHex(size_t bytes);
}  // namespace wakepc
