#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "wake_core.h"

namespace wakepc {

enum class WifiScanState { Idle, Scanning, Complete, Failed };

struct WifiNetwork {
    char ssid[33] = {};
    int32_t rssi = 0;
    bool open = false;
    bool enterprise = false;
};

struct WifiScanSnapshot {
    WifiScanState state = WifiScanState::Idle;
    std::array<WifiNetwork, 32> networks{};
    size_t count = 0;
    char errorCode[40] = {};
};

// Settings remain immutable until reboot. A separate task owns station retry,
// asynchronous scanning and SNTP; Wi-Fi callbacks never perform blocking work.
bool beginNetwork(const Config& config, const char* deviceId);
bool wifiConnected();
bool apActive();
std::string stationIp();
WifiScanSnapshot wifiScanSnapshot();
// Reuses a running scan or a result cached for ten seconds.
bool requestWifiScan();

}  // namespace wakepc
