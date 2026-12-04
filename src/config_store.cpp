#include "config_store.h"

#include <esp_system.h>
#include <utility>
#include "settings.h"

namespace wakepc {
namespace {
bool readString(JsonObjectConst object, const char* name, std::string& output,
                size_t maxLength, std::string& error) {
  const JsonVariantConst field = object[name];
  if (!field.is<const char*>()) {
    error = std::string("Missing or invalid text field: ") + name;
    return false;
  }
  const JsonString value = field.as<JsonString>();
  if (value.size() > maxLength) {
    error = std::string("Field is too long: ") + name;
    return false;
  }
  output.assign(value.c_str(), value.size());
  return true;
}

bool readNumber(JsonObjectConst object, const char* name, uint16_t& output,
                std::string& error) {
  const JsonVariantConst field = object[name];
  if (!field.is<uint16_t>()) {
    error = std::string("Invalid number: ") + name;
    return false;
  }
  output = field.as<uint16_t>();
  return true;
}

bool readPublicFields(JsonObjectConst object, Config& config, std::string& error) {
  if (!readString(object, "wifiSsid", config.wifiSsid, 32, error) ||
      !readString(object, "mqttHost", config.mqttHost, 253, error) ||
      !readString(object, "mqttUsername", config.mqttUsername, 128, error) ||
      !readString(object, "mqttCa", config.mqttCa, 4096, error) ||
      !readString(object, "topicPrefix", config.topicPrefix, 128, error) ||
      !readString(object, "wakeKey", config.wakeKey, 12, error) ||
      !readNumber(object, "mqttPort", config.mqttPort, error) ||
      !readNumber(object, "keyHoldMs", config.keyHoldMs, error)) return false;
  if (!object["mqttTls"].is<bool>()) {
    error = "mqttTls must be true or false.";
    return false;
  }
  config.mqttTls = object["mqttTls"].as<bool>();
  return true;
}
}  // namespace

std::string makeRandomHex(size_t bytes) {
  static const char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(bytes * 2);
  for (size_t i = 0; i < bytes; ++i) {
    uint8_t value;
    esp_fill_random(&value, sizeof(value));
    result += digits[value >> 4];
    result += digits[value & 0x0f];
  }
  return result;
}

void configToJson(const Config& config, JsonObject object, bool includeSecrets) {
  object["wifiSsid"] = config.wifiSsid;
  object["mqttHost"] = config.mqttHost;
  object["mqttPort"] = config.mqttPort;
  object["mqttUsername"] = config.mqttUsername;
  object["mqttTls"] = config.mqttTls;
  object["mqttCa"] = config.mqttCa;
  object["topicPrefix"] = config.topicPrefix;
  object["wakeKey"] = config.wakeKey;
  object["keyHoldMs"] = config.keyHoldMs;
  if (includeSecrets) {
    object["wifiPassword"] = config.wifiPassword;
    object["apPassword"] = config.apPassword;
    object["mqttPassword"] = config.mqttPassword;
  } else {
    object["wifiPasswordSet"] = !config.wifiPassword.empty();
    object["apPasswordSet"] = !config.apPassword.empty();
    object["mqttPasswordSet"] = !config.mqttPassword.empty();
  }
}

bool loadConfig(Preferences& preferences, Config& config, std::string& error) {
  if (!preferences.isKey("config")) return false;
  const size_t length = preferences.getBytesLength("config");
  if (length == 0 || length > MAX_CONFIG_BODY_BYTES) {
    error = "Saved configuration has an invalid size; setup is available.";
    return false;
  }
  std::string stored(length, '\0');
  if (preferences.getBytes("config", &stored[0], length) != length) {
    error = "Saved configuration could not be read; setup is available.";
    return false;
  }
  DynamicJsonDocument document(16384);
  // Parse in place; the temporary blob owns strings until they enter Config.
  if (deserializeJson(document, &stored[0], stored.size()) || !document["schema"].is<int>() ||
      document["schema"].as<int>() != 1) {
    error = "Saved configuration is invalid or from another version; setup is available.";
    return false;
  }
  Config candidate;
  const JsonObjectConst root = document.as<JsonObjectConst>();
  if (!readPublicFields(root, candidate, error) ||
      !readString(root, "wifiPassword", candidate.wifiPassword, 64, error) ||
      !readString(root, "mqttPassword", candidate.mqttPassword, 256, error)) return false;
  // Schema 1 records without an AP password remain reachable for provisioning.
  if (root.containsKey("apPassword") &&
      !readString(root, "apPassword", candidate.apPassword, 63, error)) return false;
  error = validateConfig(candidate);
  if (!error.empty()) return false;
  config = std::move(candidate);
  return true;
}

bool saveConfig(Preferences& preferences, const Config& config) {
  DynamicJsonDocument document(16384);
  document["schema"] = 1;
  configToJson(config, document.as<JsonObject>(), true);
  if (document.overflowed()) return false;
  String serialized;
  serializeJson(document, serialized);
  if (serialized.length() > MAX_CONFIG_BODY_BYTES) return false;
  // One NVS blob avoids partial credential combinations and the 4000-byte
  // NVS string limit (a valid CA certificate can itself approach 4096 bytes).
  return preferences.putBytes("config", serialized.c_str(), serialized.length()) == serialized.length();
}

bool parseConfigUpdate(JsonObjectConst object, const Config& previous,
                       Config& output, std::string& error) {
  output = previous;
  if (!readPublicFields(object, output, error)) return false;
  std::string wifiPassword;
  std::string apPassword;
  std::string mqttPassword;
  if (!readString(object, "wifiPassword", wifiPassword, 64, error) ||
      !readString(object, "mqttPassword", mqttPassword, 256, error)) return false;
  // Older clients may omit this field. Omission and blank preserve a saved
  // password; neither can return the always-on setup network to open mode.
  if (object.containsKey("apPassword") &&
      !readString(object, "apPassword", apPassword, 63, error)) return false;
  for (const char* flag : {"clearWifiPassword", "clearMqttPassword"}) {
    if (!object[flag].is<bool>()) {
      error = std::string("Invalid option: ") + flag;
      return false;
    }
  }
  const bool clearWifi = object["clearWifiPassword"].as<bool>();
  const bool clearMqtt = object["clearMqttPassword"].as<bool>();
  if ((clearWifi && !wifiPassword.empty()) || (clearMqtt && !mqttPassword.empty())) {
    error = "Choose either a new password or the clear-password option.";
    return false;
  }
  if (output.wifiSsid != previous.wifiSsid && wifiPassword.empty() && !clearWifi) {
    error = "For a different Wi-Fi network, enter its password or explicitly select an open network.";
    return false;
  }
  if (clearWifi) output.wifiPassword.clear();
  else if (!wifiPassword.empty()) output.wifiPassword = wifiPassword;
  if (clearMqtt) output.mqttPassword.clear();
  else if (!mqttPassword.empty()) output.mqttPassword = mqttPassword;
  if (!apPassword.empty()) output.apPassword = apPassword;
  if (output.apPassword.empty()) {
    error = "Set a device Wi-Fi password to protect ESP32_Config (8 to 63 printable ASCII characters).";
    return false;
  }
  error = validateConfig(output);
  return error.empty();
}
}  // namespace wakepc
