#include "config_store.h"
#include "mbedtls/x509_crt.h"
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
    CHECK(!loaded.wifiEnterprise && loaded.wifiUsername.empty() && loaded.wifiCa.empty());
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
    cJSON_DeleteItemFromObjectCaseSensitive(update.get(), "wifiEnterprise");
    cJSON_DeleteItemFromObjectCaseSensitive(update.get(), "wifiUsername");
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

void testEnterpriseCredentials() {
    const auto personal = configured();
    auto update = updateDocument(personal);
    replace(update.get(), "wifiEnterprise", cJSON_CreateBool(true));
    replace(update.get(), "wifiUsername", cJSON_CreateString("alice@example.com"));
    wakepc::Config enterprise;
    std::string error;
    CHECK(!wakepc::parseConfigUpdate(update.get(), personal, enterprise, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString("eap"));
    CHECK(wakepc::parseConfigUpdate(update.get(), personal, enterprise, error));
    CHECK(enterprise.wifiEnterprise && enterprise.wifiUsername == "alice@example.com");
    CHECK(enterprise.wifiPassword == "eap" && enterprise.wifiCa.empty() && enterprise.wifiServerPin.empty());
    CHECK(wakepc::saveConfig(enterprise));
    CHECK(fake_nvs::values["config"].find("\"schema\":3") != std::string::npos);
    CHECK(fake_nvs::values["config"].find("\"wifiCa\"") == std::string::npos);
    wakepc::Config output;
    CHECK(wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == fingerprint(enterprise));

    update = updateDocument(enterprise);
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(true));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString("fresh"));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error)); // Pin can still be learning.
    enterprise.wifiServerPin = std::string(64, 'a');
    CHECK(wakepc::saveConfig(enterprise));
    CHECK(wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == fingerprint(enterprise));

    update = updateDocument(enterprise);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(update.get(), "wifiCaSet")));
    CHECK(!cJSON_HasObjectItem(update.get(), "wifiServerPin"));
    CHECK(serialize(update.get()).find(enterprise.wifiPassword) == std::string::npos);
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    CHECK(fingerprint(output) == fingerprint(enterprise));
    replace(update.get(), "wifiCa", cJSON_CreateString("certificate"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiCa", cJSON_CreateString(""));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiServerPin", cJSON_CreateString(""));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    cJSON_DeleteItemFromObjectCaseSensitive(update.get(), "wifiServerPin");
    replace(update.get(), "clearWifiPassword", cJSON_CreateBool(true));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "clearWifiPassword", cJSON_CreateBool(false));
    replace(update.get(), "wifiUsername", cJSON_CreateString("bob@example.com"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString(std::string(127, 'p').c_str()));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    CHECK(output.wifiServerPin == enterprise.wifiServerPin && output.wifiPassword.size() == 127);
    replace(update.get(), "forgetWifiServer", cJSON_CreateString("true"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(true));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    CHECK(output.wifiServerPin.empty() && output.wifiCa.empty());
    replace(update.get(), "wifiSsid", cJSON_CreateString("Office"));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(false));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    CHECK(output.wifiServerPin.empty() && output.wifiCa.empty());
    replace(update.get(), "wifiPassword", cJSON_CreateString(""));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString(std::string(128, 'p').c_str()));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString("new"));
    replace(update.get(), "wifiUsername", cJSON_CreateString(std::string(128, 'u').c_str()));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));

    update = updateDocument(enterprise);
    replace(update.get(), "wifiEnterprise", cJSON_CreateBool(false));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    replace(update.get(), "wifiPassword", cJSON_CreateString("home-key"));
    CHECK(wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
    CHECK(!output.wifiEnterprise && output.wifiUsername.empty() && output.wifiCa.empty());
    CHECK(output.wifiServerPin.empty() && output.wifiPassword == "home-key");
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(true));
    CHECK(!wakepc::parseConfigUpdate(update.get(), enterprise, output, error));
}

void testEnterpriseStorageCompatibility() {
    // Simulate an existing schema-2 installation secured with an explicit CA.
    auto legacy = configured();
    legacy.wifiEnterprise = true;
    legacy.wifiUsername = "alice";
    legacy.wifiCa = "-----BEGIN CERTIFICATE-----\nYWJjZA==\n-----END CERTIFICATE-----\n";
    CHECK(wakepc::saveConfig(legacy));
    CHECK(fake_nvs::values["config"].find("\"schema\":2") != std::string::npos);
    wakepc::Config output;
    std::string error;
    CHECK(wakepc::loadConfig(output, error));
    CHECK(fingerprint(output) == fingerprint(legacy));
    auto update = updateDocument(legacy);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(update.get(), "wifiCaSet")));
    CHECK(!cJSON_HasObjectItem(update.get(), "wifiCa"));
    CHECK(wakepc::parseConfigUpdate(update.get(), legacy, output, error));
    CHECK(output.wifiCa == legacy.wifiCa && output.wifiServerPin.empty());
    replace(update.get(), "wifiPassword", cJSON_CreateString("replacement"));
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(true));
    CHECK(!wakepc::parseConfigUpdate(update.get(), legacy, output, error));
    replace(update.get(), "forgetWifiServer", cJSON_CreateBool(false));
    replace(update.get(), "wifiSsid", cJSON_CreateString("Other office"));
    CHECK(wakepc::parseConfigUpdate(update.get(), legacy, output, error));
    CHECK(output.wifiCa.empty() && output.wifiServerPin.empty());
    replace(update.get(), "wifiEnterprise", cJSON_CreateBool(false));
    CHECK(wakepc::parseConfigUpdate(update.get(), legacy, output, error));
    CHECK(output.wifiCa.empty() && output.wifiServerPin.empty());

    fake_x509::parseResult = 1;
    CHECK(!wakepc::loadConfig(output, error));
    fake_x509::parseResult = 0;
    fake_x509::ca = 0;
    CHECK(!wakepc::loadConfig(output, error));
    fake_x509::ca = 1;

    JsonPtr stored(wakepc::configToJson(legacy, true), cJSON_Delete);
    replace(stored.get(), "schema", cJSON_CreateNumber(2));
    replace(stored.get(), "wifiCa", cJSON_CreateString(""));
    saveDocument(stored.get());
    CHECK(!wakepc::loadConfig(output, error)); // A corrupt old CA cannot become an unpinned profile.
    replace(stored.get(), "schema", cJSON_CreateNumber(3));
    cJSON_DeleteItemFromObjectCaseSensitive(stored.get(), "wifiCa");
    saveDocument(stored.get());
    CHECK(!wakepc::loadConfig(output, error)); // Only an explicitly empty pin starts learning.
    for (const auto& pin : {std::string(63, '0'), std::string(65, '0'), std::string(64, 'A')}) {
        replace(stored.get(), "wifiServerPin", cJSON_CreateString(pin.c_str()));
        saveDocument(stored.get());
        CHECK(!wakepc::loadConfig(output, error));
    }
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
    testEnterpriseCredentials();
    testEnterpriseStorageCompatibility();
    testInvalidValuesDoNotPartlyReplaceConfig();
    testStrictJsonBoundaries();
    testMalformedPersistenceAndWriteFailure();
    std::cout << "PASS: " << checks << " native configuration checks (migration, credentials, JSON, reset, NVS failures).\n";
}
