#pragma once

#include <cstddef>
#include <cstdint>

namespace wakepc {

enum class WifiScanState { Idle, Scanning, Complete, Failed };

struct WifiNetwork {
    char ssid[33] = {};
    int32_t rssi = 0;
    bool open = false;
};

// One shared scan serves all portal clients. Copies are bounded and survive
// deletion of the Arduino scan buffer; no credentials or BSSIDs are retained.
class WifiScanner {
public:
    static constexpr size_t kMaxNetworks = 32;
    static constexpr uint32_t kCacheMs = 10000;
    static constexpr uint32_t kTimeoutMs = 8000;

    void start(uint32_t now);
    void poll(uint32_t now);
    bool busy() const { return state_ == WifiScanState::Scanning; }
    WifiScanState state() const { return state_; }
    const char* errorCode() const { return errorCode_; }
    size_t count() const { return count_; }
    const WifiNetwork& network(size_t index) const { return networks_[index]; }

private:
    void complete(int16_t count, uint32_t now);
    void fail(const char* code, uint32_t now);

    WifiScanState state_ = WifiScanState::Idle;
    WifiNetwork networks_[kMaxNetworks];
    size_t count_ = 0;
    uint32_t requestedAt_ = 0;
    uint32_t startedAt_ = 0;
    uint32_t finishedAt_ = 0;
    bool driverStarted_ = false;
    bool waitForDisconnect_ = false;
    const char* errorCode_ = "scan_failed";
};

}  // namespace wakepc
