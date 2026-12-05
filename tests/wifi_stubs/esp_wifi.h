#pragma once

#include <cstdint>

constexpr int WIFI_AUTH_OPEN = 0;
constexpr int WIFI_AUTH_WPA2_PSK = 3;

struct wifi_ap_record_t {
    uint8_t ssid[33] = {};
    int8_t rssi = 0;
    int authmode = WIFI_AUTH_OPEN;
};

int esp_wifi_scan_stop();
