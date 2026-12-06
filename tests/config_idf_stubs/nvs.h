#pragma once
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include "esp_err.h"
using nvs_handle_t = unsigned;
constexpr int NVS_READWRITE = 1;
namespace fake_nvs {
inline std::map<std::string, std::string> values;
inline int initError = ESP_OK;
inline int writeError = ESP_OK;
inline int commitError = ESP_OK;
inline unsigned eraseAllCount = 0;
}
inline esp_err_t nvs_open(const char* name, int, nvs_handle_t* handle) {
    if (std::string(name) != "wakepc") return ESP_FAIL;
    *handle = 1;
    return ESP_OK;
}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char* key, void* value, size_t* length) {
    const auto found = fake_nvs::values.find(key);
    if (found == fake_nvs::values.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (!value) { *length = found->second.size(); return ESP_OK; }
    if (*length < found->second.size()) return ESP_FAIL;
    std::memcpy(value, found->second.data(), found->second.size());
    *length = found->second.size();
    return ESP_OK;
}
inline esp_err_t nvs_set_blob(nvs_handle_t, const char* key, const void* value, size_t length) {
    if (fake_nvs::writeError != ESP_OK) return fake_nvs::writeError;
    fake_nvs::values[key].assign(static_cast<const char*>(value), length);
    return ESP_OK;
}
inline esp_err_t nvs_commit(nvs_handle_t) { return fake_nvs::commitError; }
inline esp_err_t nvs_erase_key(nvs_handle_t, const char* key) {
    return fake_nvs::values.erase(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
inline esp_err_t nvs_erase_all(nvs_handle_t) {
    ++fake_nvs::eraseAllCount;
    fake_nvs::values.clear();
    return ESP_OK;
}
