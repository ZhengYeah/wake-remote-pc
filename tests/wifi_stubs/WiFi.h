#pragma once

#include <cstdint>

constexpr int WL_CONNECTED = 3;
constexpr int WL_DISCONNECTED = 6;
constexpr int16_t WIFI_SCAN_RUNNING = -1;
constexpr int16_t WIFI_SCAN_FAILED = -2;

struct FakeWiFi {
    int status();
    bool disconnect(bool wifiOff, bool erase);
    void scanDelete();
    int16_t scanNetworks(bool async, bool hidden, bool passive, uint32_t dwell);
    int16_t scanComplete();
    void* getScanInfoByIndex(int index);
};

extern FakeWiFi WiFi;
