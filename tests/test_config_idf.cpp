#include "config_store.h"
#include "nvs.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {
using JsonPtr = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
unsigned checks = 0;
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

std::string serialize(const cJSON* value) {
    std::unique_ptr<char, decltype(&cJSON_free)> string(cJSON_PrintUnformatted(value), cJSON_free);
    CHECK(string != nullptr);
    return string.get();
}

std::string fingerprint(const wakepc::Config& config) {
    JsonPtr value(wakepc::configToJson(config, true), cJSON_Delete);
    CHECK(value != nullptr);
    return serialize(value.get());
}

JsonPtr updateDocument(const wakepc::Config& config) {
    JsonPtr object(wakepc::configToJson(config, false), cJSON_Delete);
    CHECK(object != nullptr);
    cJSON_AddStringToObject(object.get(), "wifiPassword", "");
    cJSON_AddStringToObject(object.get(), "mqttPassword", "");
    cJSON_AddStringToObject(object.get(), "apPassword", "");
    cJSON_AddBoolToObject(object.get(), "clearWifiPassword", false);
    cJSON_AddBoolToObject(object.get(), "clearMqttPassword", false);
    return object;
}

void replace(cJSON* object, const char* name, cJSON* value) {
    CHECK(value != nullptr);
    if (cJSON_HasObjectItem(object, name)) CHECK(cJSON_ReplaceItemInObjectCaseSensitive(object, name, value));
    else CHECK(cJSON_AddItemToObject(object, name, value));
}

void saveDocument(const cJSON* object) { fake_nvs::values["config"] = serialize(object); }

void testStorageInitAndSchemaMigration() {
    std::string error;
    fake_nvs::values["preserved"] = "original flash";
    fake_nvs::initError = ESP_ERR_NVS_NO_FREE_PAGES;
    CHECK(!wakepc::initConfigStore(error));
    CHECK(!error.empty());
    CHECK(fake_nvs::eraseAllCount == 0);
    CHECK(fake_nvs::values["preserved"] == "original flash");
    fake_nvs::initError = ESP_OK;
    fake_nvs::values["access_key"] = "legacy-key";
    CHECK(wakepc::initConfigStore(error));
    CHECK(wakepc::configStoreReady());
    CHECK(fake_nvs::values.count("access_key") == 0);
    CHECK(fake_nvs::values["preserved"] == "original flash");

    // Literal schema-1 record emitted by the Arduino firmware before AP
    // passwords were introduced. No Arduino parser or Preferences is used.
    fake_nvs::values["config"] = R"({"schema":1,"wifiSsid":"Home network","wifiPassword":"home-password","mqttHost":"mqtt.example.com","mqttUsername":"broker-user","mqttPassword":"broker-password","mqttCa":"","topicPrefix":"wake-pc/test","wakeKey":"SHIFT","mqttPort":1883,"keyHoldMs":100,"mqttTls":false})";
    auto loaded = configured();
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(error.empty());
    CHECK(loaded.apPassword.empty());
    CHECK(loaded.wifiPassword == "home-password");
    CHECK(loaded.mqttPassword == "broker-password");
    auto update = updateDocument(loaded);
    wakepc::Config output;
    CHECK(!wakepc::parseConfigUpdate(update.get(), loaded, output, error));
    replace(update.get(), "apPassword", cJSON_CreateString("new-device-password"));
    CHECK(wakepc::parseConfigUpdate(update.get(), loaded, output, error));
    CHECK(wakepc::saveConfig(output));
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(loaded.apPassword == "new-device-password");
}

void testSecretPrivacyAndRoundtrip() {
    const auto original = configured();
    JsonPtr publicValue(wakepc::configToJson(original, false), cJSON_Delete);
    CHECK(publicValue != nullptr);
    const std::string publicJson = serialize(publicValue.get());
    for (const char* field : {"wifiPassword", "mqttPassword", "apPassword"}) {
        CHECK(!cJSON_HasObjectItem(publicValue.get(), field));
    }
    CHECK(publicJson.find(original.wifiPassword) == std::string::npos);
    CHECK(publicJson.find(original.mqttPassword) == std::string::npos);
    CHECK(publicJson.find(original.apPassword) == std::string::npos);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(publicValue.get(), "apPasswordSet")));
    CHECK(wakepc::saveConfig(original));
    wakepc::Config loaded;
    std::string error;
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(fingerprint(loaded) == fingerprint(original));

    auto large = original;
    large.wifiSsid = "Home \"quoted\" \\ path";
    large.apPassword = "device\"pass\\word";
    large.mqttPassword = "broker\npassword\\\"";
    large.mqttTls = true;
    const std::string begin = "-----BEGIN CERTIFICATE-----\n", end = "\n-----END CERTIFICATE-----\n";
    large.mqttCa = begin + std::string(4096 - begin.size() - end.size(), 'A') + end;
    CHECK(wakepc::saveConfig(large));
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(fingerprint(loaded) == fingerprint(large));
    CHECK(wakepc::loadConfig(loaded, error));  // Parsed buffer lifetime ended.
    CHECK(fingerprint(loaded) == fingerprint(large));
}

void testCredentialUpdateRules() {
    const auto original = configured();
    auto update = updateDocument(original);
    wakepc::Config output;
    std::string error;
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(fingerprint(output) == fingerprint(original));
    cJSON_DeleteItemFromObjectCaseSensitive(update.get(), "apPassword");
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.apPassword == original.apPassword);
    replace(update.get(), "wifiSsid", cJSON_CreateString("Other network"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), original, output, error));
    replace(update.get(), "clearWifiPassword", cJSON_CreateBool(true));
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.wifiPassword.empty());
    replace(update.get(), "wifiPassword", cJSON_CreateString("new-home-password"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), original, output, error));
    replace(update.get(), "clearWifiPassword", cJSON_CreateBool(false));
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.wifiPassword == "new-home-password");
    replace(update.get(), "clearMqttPassword", cJSON_CreateBool(true));
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.mqttPassword.empty());
    replace(update.get(), "apPassword", cJSON_CreateString("replacement-password"));
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.apPassword == "replacement-password");
    CHECK(original.apPassword == "device-password");
}

void testInvalidValuesDoNotPartlyReplaceConfig() {
    const auto original = configured();
    const std::string before = fingerprint(original);
    for (const char* field : {"mqttPort", "keyHoldMs"}) {
        for (const char* token : {"-1", "65536", "100.5", "true", "\"100\"", "null", "1e999"}) {
            auto update = updateDocument(original);
            replace(update.get(), field, cJSON_Parse(token));
            auto output = original;
            std::string error;
            CHECK(!wakepc::parseConfigUpdate(update.get(), original, output, error));
            CHECK(!error.empty());
            CHECK(fingerprint(output) == before);
        }
    }
    for (const char* password : {"short", "bad\npassword", "caf\xc3\xa9-password"}) {
        auto update = updateDocument(original);
        replace(update.get(), "apPassword", cJSON_CreateString(password));
        auto output = original;
        std::string error;
        CHECK(!wakepc::parseConfigUpdate(update.get(), original, output, error));
        CHECK(fingerprint(output) == before);
    }
    auto update = updateDocument(original);
    replace(update.get(), "mqttPort", cJSON_CreateNumber(65535));
    replace(update.get(), "keyHoldMs", cJSON_CreateNumber(500));
    wakepc::Config output;
    std::string error;
    CHECK(wakepc::parseConfigUpdate(update.get(), original, output, error));
    CHECK(output.mqttPort == 65535 && output.keyHoldMs == 500);
}

void testStrictJsonBoundaries() {
    for (const std::string& input : {
        std::string("{} trailing"), std::string("{}{}"), std::string("[]"),
        std::string("{\"a\":1,\"a\":2}"), std::string(R"({"a":1,"\u0061":2})"),
        std::string(R"({"a":"valid\u0000hidden"})"),
        std::string(R"({"a":{"b":{"c":{"d":1}}}})"),
        std::string("{\"a\":\"raw\nline\"}"), std::string("{}\0hidden", 9),
        std::string(10001, ' ')}) {
        std::string error;
        JsonPtr value(wakepc::parseBoundedJson(input.data(), input.size(), error), cJSON_Delete);
        CHECK(!value);
        CHECK(!error.empty());
    }
    for (const std::string& input : {
        std::string("{} \n\t"), std::string(R"({"literal":"\\u0000"})"),
        std::string(R"({"escaped":"quote\" slash\\ braces{}[]"})"),
        std::string(R"({"a":{"b":{"c":1}}})")}) {
        std::string error;
        JsonPtr value(wakepc::parseBoundedJson(input.data(), input.size(), error), cJSON_Delete);
        CHECK(value != nullptr);
        CHECK(error.empty());
    }
}

void testMalformedPersistenceAndWriteFailure() {
    const auto original = configured();
    const auto before = fingerprint(original);
    JsonPtr stored(wakepc::configToJson(original, true), cJSON_Delete);
    cJSON_AddNumberToObject(stored.get(), "schema", 2);
    saveDocument(stored.get());
    auto output = original;
    std::string error;
    CHECK(!wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == before);
    replace(stored.get(), "schema", cJSON_CreateNumber(1));
    replace(stored.get(), "apPassword", cJSON_CreateNull());
    saveDocument(stored.get());
    CHECK(!wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == before);
    fake_nvs::values["config"] = "{\"schema\":1,\"wifiSsid\":\"valid\\u0000hidden\"}";
    CHECK(!wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == before);
    fake_nvs::writeError = ESP_FAIL;
    CHECK(!wakepc::saveConfig(original));
    fake_nvs::writeError = ESP_OK;
    fake_nvs::commitError = ESP_FAIL;
    CHECK(!wakepc::saveConfig(original));
    fake_nvs::commitError = ESP_OK;
    CHECK(wakepc::saveConfig(original));
    CHECK(wakepc::resetConfig());
    CHECK(fake_nvs::values.empty());
    CHECK(!wakepc::configStoreReady());
    CHECK(!wakepc::saveConfig(original));  // An in-flight save cannot undo reset.
    CHECK(fake_nvs::values.empty());
}
}  // namespace

int main() {
    testStorageInitAndSchemaMigration();
    testSecretPrivacyAndRoundtrip();
    testCredentialUpdateRules();
    testInvalidValuesDoNotPartlyReplaceConfig();
    testStrictJsonBoundaries();
    testMalformedPersistenceAndWriteFailure();
    std::cout << "PASS: " << checks << " native configuration checks (migration, credentials, JSON, reset, NVS failures).\n";
}
