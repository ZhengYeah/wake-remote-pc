#include "wifi_scan.h"

#include <WiFi.h>
#include <esp_wifi.h>
#include <algorithm>
#include <cstring>

#include "wake_core.h"

namespace wakepc {
namespace {
bool stronger(const WifiNetwork& a, const WifiNetwork& b) {
    return a.rssi != b.rssi ? a.rssi > b.rssi : std::strcmp(a.ssid, b.ssid) < 0;
}
}  // namespace

void WifiScanner::start(uint32_t now) {
    if (busy()) return;
    if (state_ != WifiScanState::Idle && !elapsed(now, finishedAt_, kCacheMs)) return;

    // The Arduino event task owns the buffer until it publishes completion.
    if (WiFi.scanComplete() >= 0) WiFi.scanDelete();
    count_ = 0;
    driverStarted_ = false;
    requestedAt_ = now;
    state_ = WifiScanState::Scanning;
    // The SDK rejects scans while the station is trying to connect. Cancel
    // only an unsuccessful attempt; never drop a working LAN connection.
    waitForDisconnect_ = WiFi.status() != WL_CONNECTED;
    if (waitForDisconnect_) WiFi.disconnect(false, false);
}

void WifiScanner::fail(const char* code, uint32_t now) {
    esp_wifi_scan_stop();
    // scan_stop can enqueue a completion event; do not delete a buffer while
    // Arduino's _scanDone callback is still populating it on the event task.
    if (WiFi.scanComplete() >= 0) WiFi.scanDelete();
    count_ = 0;
    errorCode_ = code;
    finishedAt_ = now;
    state_ = WifiScanState::Failed;
}

void WifiScanner::complete(int16_t count, uint32_t now) {
    for (int i = 0; i < count; ++i) {
        // Unlike the SSID(uint8_t) helpers, this accessor does not wrap at 256.
        const auto* record = static_cast<const wifi_ap_record_t*>(WiFi.getScanInfoByIndex(i));
        if (!record) continue;
        WifiNetwork candidate;
        size_t length = 0;
        bool valid = true;
        while (length < 32 && record->ssid[length]) {
            const unsigned char c = record->ssid[length];
            if (c < 0x20 || c == 0x7f) valid = false;
            candidate.ssid[length++] = static_cast<char>(c);
        }
        if (!length || !valid) continue;
        candidate.rssi = record->rssi;
        candidate.open = record->authmode == WIFI_AUTH_OPEN;
        size_t index = 0;
        while (index < count_ && std::strcmp(networks_[index].ssid, candidate.ssid) != 0) ++index;
        if (index < count_) {
            if (stronger(candidate, networks_[index])) networks_[index] = candidate;
        } else if (count_ < kMaxNetworks) {
            networks_[count_++] = candidate;
        } else {
            auto* weakest = std::max_element(networks_, networks_ + count_, stronger);
            if (stronger(candidate, *weakest)) *weakest = candidate;
        }
    }
    std::sort(networks_, networks_ + count_, stronger);
    WiFi.scanDelete();
    finishedAt_ = now;
    state_ = WifiScanState::Complete;
}

void WifiScanner::poll(uint32_t now) {
    if (!busy()) {
        // A stopped/timed-out SDK scan can deliver its completion event late.
        // Release that buffer even if the browser closed or stopped polling.
        if (WiFi.scanComplete() >= 0) WiFi.scanDelete();
        return;
    }
    if (!driverStarted_) {
        // Let the disconnect event settle without blocking USB or HTTP work.
        if (waitForDisconnect_ && !elapsed(now, requestedAt_, 250)) return;
        const int16_t result = WiFi.scanNetworks(true, false, false, 300);
        if (result == WIFI_SCAN_RUNNING) {
            driverStarted_ = true;
            startedAt_ = now;
        } else if (result >= 0) {
            complete(result, now);
        } else {
            fail("scan_failed", now);
        }
        return;
    }
    const int16_t result = WiFi.scanComplete();
    if (result >= 0) {
        complete(result, now);
    } else if (elapsed(now, startedAt_, kTimeoutMs)) {
        fail("scan_timeout", now);
    } else if (result != WIFI_SCAN_RUNNING) {
        fail("scan_failed", now);
    }
}

}  // namespace wakepc
