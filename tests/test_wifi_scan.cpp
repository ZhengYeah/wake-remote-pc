#include "wifi_scan.h"

#include <WiFi.h>
#include <esp_wifi.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
int status = WL_DISCONNECTED;
int disconnects = 0;
int starts = 0;
int deletes = 0;
int stops = 0;
int16_t startResult = WIFI_SCAN_RUNNING;
int16_t scanResult = WIFI_SCAN_RUNNING;
std::vector<wifi_ap_record_t> records;

void addNetwork(const char* ssid, int8_t rssi, bool open = false) {
    wifi_ap_record_t record;
    std::snprintf(reinterpret_cast<char*>(record.ssid), sizeof(record.ssid), "%s", ssid);
    record.rssi = rssi;
    record.authmode = open ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    records.push_back(record);
}
}  // namespace

FakeWiFi WiFi;
int FakeWiFi::status() { return ::status; }
bool FakeWiFi::disconnect(bool wifiOff, bool erase) {
    assert(!wifiOff && !erase);
    ++disconnects;
    return true;
}
void FakeWiFi::scanDelete() { ++deletes; records.clear(); }
int16_t FakeWiFi::scanNetworks(bool async, bool hidden, bool passive, uint32_t dwell) {
    assert(async && !hidden && !passive && dwell == 300);
    ++starts;
    return startResult;
}
int16_t FakeWiFi::scanComplete() { return scanResult; }
void* FakeWiFi::getScanInfoByIndex(int index) { return &records.at(index); }
int esp_wifi_scan_stop() { ++stops; return 0; }

int main() {
    using wakepc::WifiScanner;
    using wakepc::WifiScanState;

    WifiScanner scanner;
    assert(scanner.state() == WifiScanState::Idle);
    scanner.start(0);
    assert(scanner.busy() && disconnects == 1);
    scanner.start(1);
    scanner.poll(249);
    assert(disconnects == 1 && starts == 0);
    scanner.poll(250);
    assert(starts == 1);
    scanner.poll(300);
    assert(scanner.busy());

    addNetwork("", -10);
    addNetwork("bad\nname", -15);
    addNetwork("Home", -80);
    addNetwork("Guest", -60, true);
    addNetwork("Home", -30);
    addNetwork("<script>&\"", -50);
    addNetwork(" leading and trailing ", -70);
    addNetwork("01234567890123456789012345678901", -75);
    scanResult = static_cast<int16_t>(records.size());
    scanner.poll(900);
    assert(scanner.state() == WifiScanState::Complete && scanner.count() == 5);
    assert(std::strcmp(scanner.network(0).ssid, "Home") == 0);
    assert(scanner.network(0).rssi == -30 && !scanner.network(0).open);
    assert(std::strcmp(scanner.network(1).ssid, "<script>&\"") == 0);
    assert(scanner.network(2).open);
    assert(std::strcmp(scanner.network(3).ssid, " leading and trailing ") == 0);
    assert(std::strlen(scanner.network(4).ssid) == 32);
    assert(records.empty());
    scanner.start(1000);
    assert(!scanner.busy() && starts == 1 && scanner.count() == 5);

    // A healthy station is never disconnected by a refresh. More than 256
    // driver entries must not wrap through the Arduino uint8_t accessors.
    status = WL_CONNECTED;
    scanner.start(10900);
    scanner.poll(10900);
    assert(scanner.busy() && starts == 2 && disconnects == 1);
    for (int i = 0; i < 300; ++i) {
        char name[33];
        std::snprintf(name, sizeof(name), "network-%03d", i);
        addNetwork(name, i == 299 ? -1 : -100);
    }
    scanResult = static_cast<int16_t>(records.size());
    scanner.poll(12000);
    assert(scanner.count() == WifiScanner::kMaxNetworks);
    assert(std::strcmp(scanner.network(0).ssid, "network-299") == 0);
    assert(scanner.network(0).rssi == -1);

    // Empty results are a successful scan and do not retain an old list.
    scanner.start(22000);
    scanner.poll(22000);
    scanResult = 0;
    scanner.poll(22100);
    assert(scanner.state() == WifiScanState::Complete && scanner.count() == 0);

    startResult = WIFI_SCAN_FAILED;
    scanner.start(32100);
    scanner.poll(32100);
    assert(scanner.state() == WifiScanState::Failed && stops == 1);
    assert(std::strcmp(scanner.errorCode(), "scan_failed") == 0);
    scanner.start(32101);
    assert(scanner.state() == WifiScanState::Failed);
    // An unfinished late callback still owns its buffer; delete only after
    // the driver publishes completion, without requiring browser polling.
    addNetwork("late-result", -20);
    scanResult = WIFI_SCAN_RUNNING;
    scanner.poll(32200);
    assert(records.size() == 1);
    scanResult = 1;
    scanner.poll(32201);
    assert(records.empty() && scanner.count() == 0);

    startResult = WIFI_SCAN_RUNNING;
    scanResult = WIFI_SCAN_RUNNING;
    scanner.start(42100);
    scanner.poll(42100);
    scanner.poll(50100);
    assert(scanner.state() == WifiScanState::Failed && stops == 2);
    assert(std::strcmp(scanner.errorCode(), "scan_timeout") == 0);

    // Unsigned elapsed arithmetic handles a scan spanning millis rollover.
    WifiScanner rollover;
    rollover.start(0xfffffff0U);
    rollover.poll(0xfffffff0U);
    rollover.poll(100);
    assert(rollover.busy());
    scanResult = 0;
    rollover.poll(200);
    assert(rollover.state() == WifiScanState::Complete);
    assert(deletes > 0);
    std::puts("Wi-Fi scan tests passed.");
}
