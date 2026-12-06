#pragma once
using esp_err_t = int;
constexpr int ESP_OK = 0;
constexpr int ESP_FAIL = -1;
constexpr int ESP_ERR_NVS_NOT_FOUND = 0x1102;
constexpr int ESP_ERR_NVS_NO_FREE_PAGES = 0x110d;
inline const char* esp_err_to_name(int value) { return value == ESP_OK ? "ESP_OK" : "TEST_NVS_ERROR"; }
