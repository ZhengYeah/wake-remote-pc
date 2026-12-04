#include "config_store.h"

#include <cstdlib>
#include <iostream>

namespace {
unsigned int checks = 0;
void check(bool condition, const char* expression, int line) {
  ++checks;
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << expression << '\n';
    std::exit(EXIT_FAILURE);
  }
}
#define CHECK(expression) check((expression), #expression, __LINE__)

wakepc::Config configured() {
  wakepc::Config config;
  config.wifiSsid = "Home network";
  config.wifiPassword = "home-password";
  config.apPassword = "device-password";
  config.mqttHost = "mqtt.example.com";
  config.mqttPort = 1883;
  config.mqttTls = false;
  config.mqttUsername = "broker-user";
  config.mqttPassword = "broker-password";
  config.topicPrefix = "wake-pc/test";
  return config;
}

void updateDocument(DynamicJsonDocument& document, const wakepc::Config& previous) {
  wakepc::configToJson(previous, document.to<JsonObject>(), false);
  document["wifiPassword"] = "";
  document["mqttPassword"] = "";
  document["apPassword"] = "";
  document["clearWifiPassword"] = false;
  document["clearMqttPassword"] = false;
}

bool parse(const DynamicJsonDocument& document, const wakepc::Config& previous,
           wakepc::Config& output) {
  std::string error;
  const bool ok = wakepc::parseConfigUpdate(document.as<JsonObjectConst>(), previous, output, error);
  CHECK(ok == error.empty());
  return ok;
}

void storeDocument(Preferences& preferences, const DynamicJsonDocument& document) {
  std::string serialized;
  serializeJson(document, serialized);
  CHECK(preferences.putBytes("config", serialized.data(), serialized.size()) == serialized.size());
}

std::string serializedConfig(const wakepc::Config& config) {
  DynamicJsonDocument document(16384);
  wakepc::configToJson(config, document.to<JsonObject>(), true);
  std::string result;
  serializeJson(document, result);
  return result;
}

void testPrivateSerializationAndRoundtrip() {
  const auto original = configured();
  DynamicJsonDocument publicDocument(16384);
  wakepc::configToJson(original, publicDocument.to<JsonObject>(), false);
  CHECK(publicDocument["apPasswordSet"].as<bool>());
  CHECK(!publicDocument.containsKey("apPassword"));
  CHECK(!publicDocument.containsKey("wifiPassword"));
  CHECK(!publicDocument.containsKey("mqttPassword"));
  std::string publicJson;
  serializeJson(publicDocument, publicJson);
  CHECK(publicJson.find(original.apPassword) == std::string::npos);

  Preferences preferences;
  CHECK(wakepc::saveConfig(preferences, original));
  wakepc::Config loaded;
  std::string error;
  CHECK(wakepc::loadConfig(preferences, loaded, error));
  CHECK(error.empty());
  CHECK(loaded.apPassword == original.apPassword);
  CHECK(loaded.wifiPassword == original.wifiPassword);
  CHECK(loaded.mqttPassword == original.mqttPassword);
  CHECK(loaded.wifiSsid == original.wifiSsid);
  CHECK(loaded.topicPrefix == original.topicPrefix);
}

void testLegacyMigrationAndFirstSave() {
  auto legacy = configured();
  legacy.apPassword.clear();
  DynamicJsonDocument document(16384);
  document["schema"] = 1;
  wakepc::configToJson(legacy, document.as<JsonObject>(), true);
  document.remove("apPassword");  // The exact layout emitted by older firmware.
  Preferences preferences;
  storeDocument(preferences, document);
  auto loaded = configured();  // Missing legacy field must not inherit this password.
  std::string error;
  CHECK(wakepc::loadConfig(preferences, loaded, error));
  CHECK(loaded.apPassword.empty());
  CHECK(loaded.wifiPassword == legacy.wifiPassword);
  CHECK(loaded.mqttPassword == legacy.mqttPassword);

  DynamicJsonDocument update(16384);
  updateDocument(update, loaded);
  CHECK(!update["apPasswordSet"].as<bool>());
  wakepc::Config output;
  CHECK(!parse(update, loaded, output));  // Empty cannot leave persistent AP open.
  update.remove("apPassword");
  CHECK(!parse(update, loaded, output));
  update["apPassword"] = "new-device-password";
  CHECK(parse(update, loaded, output));
  CHECK(output.apPassword == "new-device-password");
  CHECK(wakepc::saveConfig(preferences, output));
  wakepc::Config restarted;
  CHECK(wakepc::loadConfig(preferences, restarted, error));
  CHECK(restarted.apPassword == "new-device-password");
}

void testPreserveAndReplacePassword() {
  const auto previous = configured();
  DynamicJsonDocument update(16384);
  updateDocument(update, previous);
  update["keyHoldMs"] = 200;
  wakepc::Config output;
  CHECK(parse(update, previous, output));
  CHECK(output.apPassword == previous.apPassword);
  CHECK(output.wifiPassword == previous.wifiPassword);
  CHECK(output.mqttPassword == previous.mqttPassword);
  CHECK(output.keyHoldMs == 200);

  update.remove("apPassword");  // Older API clients preserve a protected AP.
  CHECK(parse(update, previous, output));
  CHECK(output.apPassword == previous.apPassword);
  update["apPassword"] = "replacement-password";
  CHECK(parse(update, previous, output));
  CHECK(output.apPassword == "replacement-password");
  CHECK(previous.apPassword == "device-password");
  Preferences preferences;
  CHECK(wakepc::saveConfig(preferences, output));
  wakepc::Config restarted;
  std::string error;
  CHECK(wakepc::loadConfig(preferences, restarted, error));
  CHECK(restarted.apPassword == output.apPassword);
}

void testRejectedPasswords() {
  const auto previous = configured();
  DynamicJsonDocument update(16384);
  updateDocument(update, previous);
  wakepc::Config output;
  for (const auto& password : {
      std::string("short"), std::string(64, 'x'), std::string("bad\npassword"),
      std::string("bad\0password", 12), std::string("caf\xc3\xa9-password"),
      std::string("bad\x7fpassword")}) {
    update["apPassword"] = password;
    CHECK(!parse(update, previous, output));
  }
  update["apPassword"] = 12345678;
  CHECK(!parse(update, previous, output));
  update["apPassword"] = nullptr;
  CHECK(!parse(update, previous, output));
  update["apPassword"] = false;
  CHECK(!parse(update, previous, output));
  update["apPassword"] = "12345678";
  CHECK(parse(update, previous, output));
  CHECK(output.apPassword == "12345678");
  update["apPassword"] = std::string(63, '~');
  CHECK(parse(update, previous, output));
  CHECK(output.apPassword.size() == 63);
}

void testMalformedStoredPassword() {
  DynamicJsonDocument document(16384);
  document["schema"] = 1;
  wakepc::configToJson(configured(), document.as<JsonObject>(), true);
  Preferences preferences;
  wakepc::Config loaded;
  std::string error;
  document["apPassword"] = nullptr;
  storeDocument(preferences, document);
  CHECK(!wakepc::loadConfig(preferences, loaded, error));
  document["apPassword"] = "short";
  storeDocument(preferences, document);
  CHECK(!wakepc::loadConfig(preferences, loaded, error));
}

void testNumericTypesAndBounds() {
  const auto previous = configured();
  const std::string before = serializedConfig(previous);
  for (const char* field : {"mqttPort", "keyHoldMs"}) {
    for (const char* input : {"-1", "65536", "100.5", "true", "\"100\""}) {
      DynamicJsonDocument value(64);
      CHECK(!deserializeJson(value, input));
      DynamicJsonDocument update(16384);
      updateDocument(update, previous);
      update[field].set(value.as<JsonVariantConst>());
      wakepc::Config output;
      std::string error;
      CHECK(!wakepc::parseConfigUpdate(update.as<JsonObjectConst>(), previous, output, error));
      CHECK(error == std::string("Invalid number: ") + field);

      DynamicJsonDocument stored(16384);
      stored["schema"] = 1;
      wakepc::configToJson(previous, stored.as<JsonObject>(), true);
      stored[field].set(value.as<JsonVariantConst>());
      Preferences preferences;
      storeDocument(preferences, stored);
      auto loaded = previous;
      error.clear();
      CHECK(!wakepc::loadConfig(preferences, loaded, error));
      CHECK(error == std::string("Invalid number: ") + field);
      CHECK(serializedConfig(loaded) == before);  // Failed loads cannot partly replace settings.
    }
  }
  DynamicJsonDocument update(16384);
  updateDocument(update, previous);
  update["mqttPort"] = 65535;
  update["keyHoldMs"] = 500;
  wakepc::Config output;
  CHECK(parse(update, previous, output));
  CHECK(output.mqttPort == 65535 && output.keyHoldMs == 500);
}

void testEscapedStringsAndMaximumCertificate() {
  auto original = configured();
  original.wifiSsid = "Home \"quoted\" \\ path";
  original.wifiPassword = "home\"pass\\word";
  original.apPassword = "device\"pass\\word";
  original.mqttUsername = "user\t\"quoted\"\\path";
  original.mqttPassword = "broker\npassword\\\"";
  original.mqttTls = true;
  const std::string begin = "-----BEGIN CERTIFICATE-----\n";
  const std::string end = "\n-----END CERTIFICATE-----\n";
  original.mqttCa = begin + std::string(4096 - begin.size() - end.size(), 'A') + end;
  CHECK(wakepc::validateConfig(original).empty());
  Preferences preferences;
  CHECK(wakepc::saveConfig(preferences, original));
  wakepc::Config loaded;
  std::string error;
  CHECK(wakepc::loadConfig(preferences, loaded, error));
  CHECK(loaded.mqttCa.size() == 4096);
  CHECK(serializedConfig(loaded) == serializedConfig(original));
  // Loading again must still work after the first parse buffer has been destroyed.
  wakepc::Config reloaded;
  CHECK(wakepc::loadConfig(preferences, reloaded, error));
  CHECK(serializedConfig(reloaded) == serializedConfig(original));
}

void testStoredNullCharactersDoNotTruncateValidation() {
  const auto previous = configured();
  const std::string before = serializedConfig(previous);
  for (const char* field : {"wifiSsid", "wifiPassword", "apPassword", "mqttUsername",
                            "mqttPassword", "mqttCa", "topicPrefix"}) {
    DynamicJsonDocument document(16384);
    document["schema"] = 1;
    wakepc::configToJson(previous, document.as<JsonObject>(), true);
    document[field] = std::string("valid\0suffix", 12);
    Preferences preferences;
    storeDocument(preferences, document);
    auto loaded = previous;
    std::string error;
    CHECK(!wakepc::loadConfig(preferences, loaded, error));
    CHECK(!error.empty());
    CHECK(serializedConfig(loaded) == before);
  }
}
}  // namespace

int main() {
  testPrivateSerializationAndRoundtrip();
  testLegacyMigrationAndFirstSave();
  testPreserveAndReplacePassword();
  testRejectedPasswords();
  testMalformedStoredPassword();
  testNumericTypesAndBounds();
  testEscapedStringsAndMaximumCertificate();
  testStoredNullCharactersDoNotTruncateValidation();
  std::cout << "PASS: " << checks << " config-store checks (AP credentials, privacy, persistence, migration).\n";
  return EXIT_SUCCESS;
}
