#include "config_store.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include "esp_random.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "settings.h"

namespace wakepc {
namespace {
using JsonPtr = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
std::mutex storageMutex;
nvs_handle_t storageHandle = 0;
std::atomic<bool> storageReady{false};
bool resetRequested = false;

const cJSON* field(const cJSON* object, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

bool readString(const cJSON* object, const char* name, std::string& output,
                size_t maxLength, std::string& error) {
    const cJSON* value = field(object, name);
    if (!cJSON_IsString(value) || !value->valuestring) {
        error = std::string("Missing or invalid text field: ") + name;
        return false;
    }
    const size_t length = std::strlen(value->valuestring);
    if (length > maxLength) {
        error = std::string("Field is too long: ") + name;
        return false;
    }
    output.assign(value->valuestring, length);
    return true;
}

bool readNumber(const cJSON* object, const char* name, uint16_t& output,
                std::string& error) {
    const cJSON* value = field(object, name);
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        value->valuedouble < 0 || value->valuedouble > 65535 ||
        std::floor(value->valuedouble) != value->valuedouble) {
        error = std::string("Invalid integer: ") + name;
        return false;
    }
    output = static_cast<uint16_t>(value->valuedouble);
    return true;
}

bool readPublicFields(const cJSON* object, Config& config, std::string& error) {
    if (!cJSON_IsObject(object)) {
        error = "Configuration must be a JSON object.";
        return false;
    }
    if (!readString(object, "wifiSsid", config.wifiSsid, 32, error) ||
        !readString(object, "mqttHost", config.mqttHost, 253, error) ||
        !readString(object, "mqttUsername", config.mqttUsername, 128, error) ||
        !readString(object, "mqttCa", config.mqttCa, 4096, error) ||
        !readString(object, "topicPrefix", config.topicPrefix, 128, error) ||
        !readString(object, "wakeKey", config.wakeKey, 12, error) ||
        !readNumber(object, "mqttPort", config.mqttPort, error) ||
        !readNumber(object, "keyHoldMs", config.keyHoldMs, error)) return false;
    if (!cJSON_IsBool(field(object, "mqttTls"))) {
        error = "mqttTls must be true or false.";
        return false;
    }
    config.mqttTls = cJSON_IsTrue(field(object, "mqttTls"));
    const cJSON* enterprise = field(object, "wifiEnterprise");
    if (enterprise && !cJSON_IsBool(enterprise)) {
        error = "wifiEnterprise must be true or false.";
        return false;
    }
    config.wifiEnterprise = cJSON_IsTrue(enterprise);
    if (config.wifiEnterprise) {
        if (!readString(object, "wifiUsername", config.wifiUsername, kMaxEapCredentialBytes, error)) return false;
    } else {
        config.wifiUsername.clear();
    }
    return true;
}

std::string validateStoredConfig(const Config& config) {
    std::string error = validateConfig(config);
    if (!error.empty() || config.wifiCa.empty()) return error;
    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    bool valid = mbedtls_x509_crt_parse(&chain,
        reinterpret_cast<const unsigned char*>(config.wifiCa.c_str()), config.wifiCa.size() + 1) == 0;
    for (const mbedtls_x509_crt* cert = &chain; valid && cert; cert = cert->next) {
        valid = mbedtls_x509_crt_get_ca_istrue(cert) == 1;
    }
    mbedtls_x509_crt_free(&chain);
    return valid ? "" : "The saved enterprise Wi-Fi CA certificate is invalid.";
}

// cJSON represents strings as C strings. 
// Reject a decoded U+0000 before parsing so a suffix cannot disappear during validation or NVS round-tripping. 
// Also bound nesting before cJSON allocates a recursive parse tree.
bool lexicalBounds(const char* data, size_t length, std::string& error) {
    bool inString = false;
    unsigned depth = 0;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) {
            error = "JSON may not contain null bytes.";
            return false;
        }
        if (inString) {
            if (c < 0x20) {
                error = "JSON strings may not contain unescaped control characters.";
                return false;
            }
            if (c == '\\') {
                if (i + 1 >= length) break;  // The JSON parser reports this.
                const char escaped = data[++i];
                if (escaped == 'u' && i + 4 < length) {
                    if (data[i + 1] == '0' && data[i + 2] == '0' &&
                        data[i + 3] == '0' && data[i + 4] == '0') {
                        error = "JSON strings may not contain U+0000.";
                        return false;
                    }
                    i += 4;
                }
            } else if (c == '"') {
                inString = false;
            }
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            if (++depth > 3) {
                error = "JSON nesting exceeds the supported depth.";
                return false;
            }
        } else if (c == '}' || c == ']') {
            if (depth) --depth;
        }
    }
    return true;
}

bool uniqueKeys(const cJSON* node) {
    if (!node) return true;
    if (cJSON_IsObject(node)) {
        for (const cJSON* a = node->child; a; a = a->next) {
            for (const cJSON* b = a->next; b; b = b->next) {
                if (a->string && b->string && std::strcmp(a->string, b->string) == 0) {
                    return false;
                }
            }
        }
    }
    for (const cJSON* child = node->child; child; child = child->next) {
        if (!uniqueKeys(child)) return false;
    }
    return true;
}
}  // namespace

cJSON* parseBoundedJson(const char* data, size_t length, std::string& error) {
    error.clear();
    if (!data || !length || length > MAX_CONFIG_BODY_BYTES) {
        error = "Configuration is missing or too large.";
        return nullptr;
    }
    if (!lexicalBounds(data, length, error)) return nullptr;
    const std::string terminated(data, length);
    const char* end = nullptr;
    JsonPtr document(cJSON_ParseWithLengthOpts(terminated.c_str(), terminated.size() + 1,
                                              &end, true), cJSON_Delete);
    if (!document || !cJSON_IsObject(document.get())) {
        error = "Configuration must be one valid JSON object, without trailing data.";
        return nullptr;
    }
    if (!uniqueKeys(document.get())) {
        error = "JSON objects may not contain duplicate field names.";
        return nullptr;
    }
    return document.release();
}

std::string makeRandomHex(size_t bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes * 2);
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t value;
        esp_fill_random(&value, sizeof(value));
        result += digits[value >> 4];
        result += digits[value & 15];
    }
    return result;
}

cJSON* configToJson(const Config& config, bool includeSecrets) {
    JsonPtr object(cJSON_CreateObject(), cJSON_Delete);
    if (!object) return nullptr;
    bool ok = true;
    const auto text = [&](const char* name, const std::string& value) {
        ok &= cJSON_AddStringToObject(object.get(), name, value.c_str()) != nullptr;
    };
    text("wifiSsid", config.wifiSsid);
    if (config.wifiEnterprise || !includeSecrets) {
        ok &= cJSON_AddBoolToObject(object.get(), "wifiEnterprise", config.wifiEnterprise) != nullptr;
        text("wifiUsername", config.wifiUsername);
    }
    text("mqttHost", config.mqttHost);
    text("mqttUsername", config.mqttUsername);
    text("mqttCa", config.mqttCa);
    text("topicPrefix", config.topicPrefix);
    text("wakeKey", config.wakeKey);
    ok &= cJSON_AddNumberToObject(object.get(), "mqttPort", config.mqttPort) != nullptr;
    ok &= cJSON_AddNumberToObject(object.get(), "keyHoldMs", config.keyHoldMs) != nullptr;
    ok &= cJSON_AddBoolToObject(object.get(), "mqttTls", config.mqttTls) != nullptr;
    if (includeSecrets) {
        if (config.wifiEnterprise) {
            if (config.wifiCa.empty()) text("wifiServerPin", config.wifiServerPin);
            else text("wifiCa", config.wifiCa);
        }
        text("wifiPassword", config.wifiPassword);
        text("apPassword", config.apPassword);
        text("mqttPassword", config.mqttPassword);
    } else {
        ok &= cJSON_AddBoolToObject(object.get(), "wifiCaSet", !config.wifiCa.empty()) != nullptr;
        ok &= cJSON_AddBoolToObject(object.get(), "wifiPasswordSet", !config.wifiPassword.empty()) != nullptr;
        ok &= cJSON_AddBoolToObject(object.get(), "apPasswordSet", !config.apPassword.empty()) != nullptr;
        ok &= cJSON_AddBoolToObject(object.get(), "mqttPasswordSet", !config.mqttPassword.empty()) != nullptr;
    }
    return ok ? object.release() : nullptr;
}

bool initConfigStore(std::string& error) {
    std::lock_guard<std::mutex> lock(storageMutex);
    error.clear();
    if (storageReady.load()) return true;
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        error = std::string("NVS initialization failed: ") + esp_err_to_name(err) +
                ". Existing flash was preserved; use an explicit erase only if recovery is intended.";
        return false;
    }
    err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &storageHandle);
    if (err != ESP_OK) {
        error = std::string("Settings namespace could not be opened: ") + esp_err_to_name(err);
        return false;
    }
    // Current firmware no longer requires the old serial-only device key.
    err = nvs_erase_key(storageHandle, "access_key");
    if (err == ESP_OK) err = nvs_commit(storageHandle);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        error = "The unused legacy device key could not be removed.";
    }
    resetRequested = false;
    storageReady.store(true);
    return true;
}

bool configStoreReady() { return storageReady.load(); }

bool loadConfig(Config& config, std::string& error) {
    std::lock_guard<std::mutex> lock(storageMutex);
    error.clear();
    if (!storageReady.load() || resetRequested) return false;
    size_t length = 0;
    esp_err_t err = nvs_get_blob(storageHandle, "config", nullptr, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) return false;
    if (err != ESP_OK || !length || length > MAX_CONFIG_BODY_BYTES) {
        error = "Saved configuration has an invalid size or could not be read; setup is available.";
        return false;
    }
    std::string stored(length, '\0');
    if (nvs_get_blob(storageHandle, "config", stored.data(), &length) != ESP_OK ||
        length != stored.size()) {
        error = "Saved configuration could not be read; setup is available.";
        return false;
    }
    JsonPtr document(parseBoundedJson(stored.data(), stored.size(), error), cJSON_Delete);
    if (!document) return false;
    const cJSON* schema = field(document.get(), "schema");
    if (!cJSON_IsNumber(schema) || (schema->valuedouble != 1 && schema->valuedouble != 2 && schema->valuedouble != 3)) {
        error = "Saved configuration is from an unsupported schema; setup is available.";
        return false;
    }
    Config candidate;
    if (!readPublicFields(document.get(), candidate, error)) return false;
    if (candidate.wifiEnterprise != (schema->valueint != 1)) {
        error = "Saved Wi-Fi mode does not match the configuration schema.";
        return false;
    }
    if (schema->valueint == 2) {
        if (!readString(document.get(), "wifiCa", candidate.wifiCa, kMaxWifiCaBytes, error)) return false;
        if (candidate.wifiCa.empty() || field(document.get(), "wifiServerPin")) {
            error = "Saved enterprise Wi-Fi CA settings are invalid.";
            return false;
        }
    } else if (schema->valueint == 3) {
        if (!readString(document.get(), "wifiServerPin", candidate.wifiServerPin, 64, error)) return false;
        if (field(document.get(), "wifiCa")) {
            error = "Saved enterprise Wi-Fi fingerprint settings are invalid.";
            return false;
        }
    }
    if (!readString(document.get(), "wifiPassword", candidate.wifiPassword,
                    candidate.wifiEnterprise ? kMaxEapCredentialBytes : 64, error) ||
        !readString(document.get(), "mqttPassword", candidate.mqttPassword, 256, error)) return false;
    // Existing schema-1 Arduino records may precede the AP password field.
    if (field(document.get(), "apPassword") &&
        !readString(document.get(), "apPassword", candidate.apPassword, 63, error)) return false;
    error = validateStoredConfig(candidate);
    if (!error.empty()) return false;
    config = std::move(candidate);
    return true;
}

bool saveConfig(const Config& config) {
    if (!validateStoredConfig(config).empty()) return false;
    JsonPtr document(configToJson(config, true), cJSON_Delete);
    // Older firmware must never use an enterprise account password as a PSK.
    const int enterpriseSchema = config.wifiCa.empty() ? 3 : 2;
    if (!document || !cJSON_AddNumberToObject(document.get(), "schema", config.wifiEnterprise ? enterpriseSchema : 1)) return false;
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(document.get()), cJSON_free);
    if (!text) return false;
    const size_t length = std::strlen(text.get());
    if (length > MAX_CONFIG_BODY_BYTES) return false;
    std::lock_guard<std::mutex> lock(storageMutex);
    if (!storageReady.load() || resetRequested) return false;
    // One blob avoids mismatched credential fields if power disappears during an update.
    return nvs_set_blob(storageHandle, "config", text.get(), length) == ESP_OK &&
           nvs_commit(storageHandle) == ESP_OK;
}

bool resetConfig() {
    std::lock_guard<std::mutex> lock(storageMutex);
    if (!storageReady.load()) return false;
    if (nvs_erase_all(storageHandle) != ESP_OK || nvs_commit(storageHandle) != ESP_OK) return false;
    // A concurrent HTTP save may not restore settings after the reset wins.
    resetRequested = true;
    storageReady.store(false);
    return true;
}

bool parseConfigUpdate(const cJSON* object, const Config& previous,
                       Config& output, std::string& error) {
    error.clear();
    Config candidate = previous;
    if (!readPublicFields(object, candidate, error)) return false;
    std::string wifiPassword, apPassword, mqttPassword;
    if (!readString(object, "wifiPassword", wifiPassword, candidate.wifiEnterprise ? kMaxEapCredentialBytes : 64, error) ||
        !readString(object, "mqttPassword", mqttPassword, 256, error)) return false;
    if (field(object, "apPassword") &&
        !readString(object, "apPassword", apPassword, 63, error)) return false;
    for (const char* flag : {"clearWifiPassword", "clearMqttPassword"}) {
        if (!cJSON_IsBool(field(object, flag))) {
            error = std::string("Invalid boolean option: ") + flag;
            return false;
        }
    }
    const bool clearWifi = cJSON_IsTrue(field(object, "clearWifiPassword"));
    const bool clearMqtt = cJSON_IsTrue(field(object, "clearMqttPassword"));
    if ((clearWifi && !wifiPassword.empty()) || (clearMqtt && !mqttPassword.empty())) {
        error = "Choose either a new password or the clear-password option.";
        return false;
    }
    const bool sameNetwork = candidate.wifiSsid == previous.wifiSsid &&
                             candidate.wifiEnterprise == previous.wifiEnterprise;
    const cJSON* ca = field(object, "wifiCa");
    if (ca && (!cJSON_IsString(ca) || !ca->valuestring || ca->valuestring[0])) {
        error = "Wi-Fi certificate uploads are unsupported.";
        return false;
    }
    if (field(object, "wifiServerPin")) {
        error = "The device learns the enterprise Wi-Fi server fingerprint during connection.";
        return false;
    }
    const cJSON* forgetServer = field(object, "forgetWifiServer");
    if (forgetServer && !cJSON_IsBool(forgetServer)) {
        error = "forgetWifiServer must be true or false.";
        return false;
    }
    if (cJSON_IsTrue(forgetServer)) {
        if (!sameNetwork || !candidate.wifiEnterprise || !previous.wifiCa.empty() || wifiPassword.empty()) {
            error = "Relearning the server requires the saved fingerprint-based enterprise network and its password.";
            return false;
        }
        candidate.wifiServerPin.clear();
    }
    if (!sameNetwork) {
        candidate.wifiCa.clear();
        candidate.wifiServerPin.clear();
    }
    if (candidate.wifiEnterprise) {
        if (clearWifi) {
            error = "Enterprise Wi-Fi requires an account password.";
            return false;
        }
        if (wifiPassword.empty() && (!sameNetwork || candidate.wifiUsername != previous.wifiUsername)) {
            error = "Enter your enterprise Wi-Fi password for the selected network and username.";
            return false;
        }
    } else if (!sameNetwork && wifiPassword.empty() && !clearWifi) {
        error = "For a different Wi-Fi network, enter its password or explicitly select an open network.";
        return false;
    }
    if (clearWifi) candidate.wifiPassword.clear();
    else if (!wifiPassword.empty()) candidate.wifiPassword = wifiPassword;
    if (clearMqtt) candidate.mqttPassword.clear();
    else if (!mqttPassword.empty()) candidate.mqttPassword = mqttPassword;
    if (!apPassword.empty()) candidate.apPassword = apPassword;
    if (candidate.apPassword.empty()) {
        error = "Set a device Wi-Fi password to protect ESP32_Config (8 to 63 printable ASCII characters).";
        return false;
    }
    error = validateStoredConfig(candidate);
    if (!error.empty()) return false;
    output = std::move(candidate);
    return true;
}
}  // namespace wakepc
