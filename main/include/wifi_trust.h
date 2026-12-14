#pragma once

#include <cstdint>
#include <string>

#include "wake_core.h"

namespace wakepc {
struct WifiServerTrust {
    std::string fingerprint;
    bool saved = false;
    bool changed = false;
};

bool configureWifiTrust(const Config& config);
WifiServerTrust wifiServerTrust();
// The Wi-Fi event handler confirms successful authentication. 
// The network worker handles persistence separately so the event handler never writes flash.
void confirmWifiServer();
void persistWifiServer(uint32_t now);
}  // namespace wakepc
