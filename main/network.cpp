#include "network.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "esp_eap_client.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "captive_dns.h"
#include "runtime.h"
#include "settings.h"
#include "wifi_trust.h"

namespace wakepc {
namespace {
constexpr char kTag[] = "network";
constexpr uint32_t kScanCacheMs = 10000;
constexpr uint32_t kScanTimeoutMs = 8000;
constexpr uint32_t kConnectRetryMs = 30000;
bool stationConfigured = false;
esp_netif_t* stationNetif = nullptr;
esp_netif_t* accessPointNetif = nullptr;
std::atomic<bool> stationStarted{false};
std::atomic<bool> stationConnected{false};
std::atomic<bool> accessPointActive{false};
std::atomic<uint32_t> stationAddress{0};
std::atomic<bool> reconnectAfterLoss{false};
std::atomic<bool> scanRequested{false};
std::atomic<bool> scanCompleted{false};
std::atomic<uint32_t> scanStatus{0};
SemaphoreHandle_t scanMutex = nullptr;
WifiScanSnapshot scanSnapshot;
uint32_t scanFinishedAt = 0;  // Protected by scanMutex.

// Handles Wi-Fi and IP events, updating the shared station, access points, and scan state flags.
void networkEvent(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            stationStarted.store(true);
            break;
        case WIFI_EVENT_STA_CONNECTED:
            confirmWifiServer();
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            if (stationConnected.exchange(false)) reconnectAfterLoss.store(true);
            stationAddress.store(0);
            break;
        case WIFI_EVENT_AP_START:
            accessPointActive.store(true);
            break;
        case WIFI_EVENT_AP_STOP:
            accessPointActive.store(false);
            break;
        case WIFI_EVENT_SCAN_DONE: {
            const auto* event = static_cast<wifi_event_sta_scan_done_t*>(data);
            scanStatus.store(event ? event->status : 1);
            scanCompleted.store(true);
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const auto* event = static_cast<ip_event_got_ip_t*>(data);
        if (event) {
            stationAddress.store(event->ip_info.ip.addr);
            stationConnected.store(true);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        stationConnected.store(false);
        stationAddress.store(0);
    }
}

// Orders networks by descending signal strength, breaking ties by SSID.
bool stronger(const WifiNetwork& a, const WifiNetwork& b) {
    return a.rssi != b.rssi ? a.rssi > b.rssi : std::strcmp(a.ssid, b.ssid) < 0;
}

// Applies the WPA2-Enterprise (PEAP) credentials and trust settings, 
// then enables enterprise mode on the station. Returns true on success.
bool enableEnterprise(const Config& config) {
    const auto* username = reinterpret_cast<const uint8_t*>(config.wifiUsername.data());
    const auto* password = reinterpret_cast<const uint8_t*>(config.wifiPassword.data());
    return esp_eap_client_set_identity(username, config.wifiUsername.size()) == ESP_OK &&
           esp_eap_client_set_username(username, config.wifiUsername.size()) == ESP_OK &&
           esp_eap_client_set_password(password, config.wifiPassword.size()) == ESP_OK &&
           configureWifiTrust(config) &&
           esp_eap_client_set_eap_methods(ESP_EAP_TYPE_PEAP) == ESP_OK &&
           esp_wifi_sta_enterprise_enable() == ESP_OK;
}

// Publishes the scan outcome: on success collects de-duplicated networks
// sorted strongest first; on failure records the error code. 
// Always frees the driver's AP list.
void finishScan(bool success, const char* error, uint32_t now) {
    WifiScanSnapshot result;
    result.state = success ? WifiScanState::Complete : WifiScanState::Failed;
    if (success) {
        uint16_t count = 0;
        if (esp_wifi_scan_get_ap_num(&count) != ESP_OK) {
            result.state = WifiScanState::Failed;
            error = "scan_failed";
        } else {
            // Consume records one at a time: RAM use is fixed even in a dense environment. 
            // Always release the SDK's remaining result buffer.
            for (uint16_t i = 0; i < count; ++i) {
                wifi_ap_record_t record{};
                if (esp_wifi_scan_get_ap_record(&record) != ESP_OK) break;
                WifiNetwork candidate;
                bool valid = true;
                size_t length = 0;
                while (length < 32 && record.ssid[length]) {
                    const uint8_t c = record.ssid[length];
                    if (c < 0x20 || c == 0x7f) valid = false;
                    candidate.ssid[length++] = static_cast<char>(c);
                }
                if (!length || !valid) continue;
                candidate.rssi = record.rssi;
                candidate.open = record.authmode == WIFI_AUTH_OPEN;
                candidate.enterprise = record.authmode == WIFI_AUTH_WPA2_ENTERPRISE ||
                                       record.authmode == WIFI_AUTH_WPA2_WPA3_ENTERPRISE ||
                                       record.authmode == WIFI_AUTH_WPA3_ENTERPRISE;
                size_t index = 0;
                while (index < result.count &&
                       std::strcmp(result.networks[index].ssid, candidate.ssid) != 0) ++index;
                if (index < result.count) {
                    if (stronger(candidate, result.networks[index])) result.networks[index] = candidate;
                } else if (result.count < result.networks.size()) {
                    result.networks[result.count++] = candidate;
                } else {
                    auto weakest = std::max_element(result.networks.begin(), result.networks.end(), stronger);
                    if (stronger(candidate, *weakest)) *weakest = candidate;
                }
            }
            std::sort(result.networks.begin(), result.networks.begin() + result.count, stronger);
        }
    }
    esp_wifi_clear_ap_list();
    if (result.state == WifiScanState::Failed) {
        std::snprintf(result.errorCode, sizeof(result.errorCode), "%s", error ? error : "scan_failed");
    }
    xSemaphoreTake(scanMutex, portMAX_DELAY);
    scanSnapshot = result;
    scanFinishedAt = now;
    xSemaphoreGive(scanMutex);
}

// Background task that drives Wi-Fi scans, station (re)connection attempts, and SNTP startup.
void networkWorker(void*) {
    bool firstConnect = true;
    uint32_t lastConnectAt = 0;
    bool scanPending = false;
    bool scanRunning = false;
    uint32_t scanBeganAt = 0;
    uint32_t scanRequestedAt = 0;
    bool sntpStarted = false;
    bool sntpAttempted = false;
    uint32_t lastSntpAttemptAt = 0;
    bool hadIp = false;
    for (;;) {
        const uint32_t now = millisNow();
        persistWifiServer(now);
        if (scanRequested.exchange(false)) {
            scanPending = true;
            scanRequestedAt = now;
            scanCompleted.store(false);
            // The driver rejects scans during association. 
            // Cancel only an unsuccessful association; keep a working LAN connection intact.
            if (!stationConnected.load()) esp_wifi_disconnect();
        }
        if (scanPending && elapsed(now, scanRequestedAt, 250)) {
            wifi_scan_config_t scanConfig{};
            scanConfig.show_hidden = false;
            scanConfig.scan_type = WIFI_SCAN_TYPE_ACTIVE;
            scanConfig.scan_time.active.min = 100;
            scanConfig.scan_time.active.max = 300;
            scanCompleted.store(false);
            const esp_err_t error = esp_wifi_scan_start(&scanConfig, false);
            scanPending = false;
            if (error == ESP_OK) {
                scanRunning = true;
                scanBeganAt = now;
            } else {
                finishScan(false, "scan_failed", now);
                firstConnect = true;
            }
        }
        if (scanRunning && scanCompleted.exchange(false)) {
            finishScan(scanStatus.load() == 0, "scan_failed", now);
            scanRunning = false;
            firstConnect = true;
        } else if (scanRunning && elapsed(now, scanBeganAt, kScanTimeoutMs)) {
            esp_wifi_scan_stop();
            finishScan(false, "scan_timeout", now);
            scanRunning = false;
            firstConnect = true;
        } else if (!scanRunning && !scanPending && scanCompleted.exchange(false)) {
            // A timed-out/stopped scan can deliver a late completion event.
            esp_wifi_clear_ap_list();
        }
        if (reconnectAfterLoss.exchange(false)) firstConnect = true;
        if (stationConfigured && stationStarted.load() && !stationConnected.load() &&
            !scanPending && !scanRunning &&
            (firstConnect || elapsed(now, lastConnectAt, kConnectRetryMs))) {
            firstConnect = false;
            lastConnectAt = now;
            esp_wifi_disconnect();
            const esp_err_t error = esp_wifi_connect();
            if (error != ESP_OK) ESP_LOGW(kTag, "Station connect: %s", esp_err_to_name(error));
        }
        const bool haveIp = stationConnected.load();
        if (haveIp && !hadIp) {
            ESP_LOGI(kTag, "Configuration page: http://%s/", stationIp().c_str());
            if (sntpStarted) esp_netif_sntp_start();
        }
        if (haveIp && !sntpStarted &&
            (!sntpAttempted || elapsed(now, lastSntpAttemptAt, kConnectRetryMs))) {
            sntpAttempted = true;
            lastSntpAttemptAt = now;
            esp_sntp_config_t timeConfig = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            timeConfig.wait_for_sync = false;
#if CONFIG_LWIP_SNTP_MAX_SERVERS >= 3
            timeConfig.num_of_servers = 3;
            timeConfig.servers[1] = "time.cloudflare.com";
            timeConfig.servers[2] = "time.google.com";
#endif
            sntpStarted = esp_netif_sntp_init(&timeConfig) == ESP_OK;
            if (!sntpStarted) ESP_LOGW(kTag, "Unable to start SNTP; retrying. TLS MQTT waits for a valid clock.");
        }
        hadIp = haveIp;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// Background task serving captive-portal DNS on 192.168.4.1:53 for clients on the setup AP subnet.
void dnsWorker(void*) {
    for (;;) {
        const int socketFd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socketFd < 0) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        timeval timeout{1, 0};
        setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(53);
        inet_pton(AF_INET, "192.168.4.1", &local.sin_addr);
        if (bind(socketFd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) {
            close(socketFd);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        while (true) {
            uint8_t packet[512];
            sockaddr_in sender{};
            socklen_t senderLength = sizeof(sender);
            const int length = recvfrom(socketFd, packet, sizeof(packet), 0,
                                        reinterpret_cast<sockaddr*>(&sender), &senderLength);
            if (length < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
                break;
            }
            if (!accessPointActive.load() ||
                (ntohl(sender.sin_addr.s_addr) & 0xffffff00U) != 0xc0a80400U) continue;
            const size_t responseLength = captiveDnsAnswer(packet, static_cast<size_t>(length), sizeof(packet));
            if (responseLength) {
                sendto(socketFd, packet, responseLength, 0,
                       reinterpret_cast<const sockaddr*>(&sender), senderLength);
            }
        }
        close(socketFd);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
}  // namespace

// Initializes the network stack, configures the setup AP and optional station, 
// then starts Wi-Fi and the worker tasks. Returns false on a fatal setup failure.
bool beginNetwork(const Config& config, const char* deviceId) {
    scanMutex = xSemaphoreCreateMutex();
    if (!scanMutex) return false;
    esp_err_t error = esp_netif_init();
    if (error != ESP_OK) return false;
    error = esp_event_loop_create_default();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) return false;
    stationNetif = esp_netif_create_default_wifi_sta();
    accessPointNetif = esp_netif_create_default_wifi_ap();
    if (!stationNetif || !accessPointNetif) return false;
    const std::string hostname = std::string("wakepc-") + deviceId;
    if (esp_netif_set_hostname(stationNetif, hostname.c_str()) != ESP_OK) return false;

    esp_netif_dhcps_stop(accessPointNetif);
    esp_netif_ip_info_t apInfo{};
    IP4_ADDR(&apInfo.ip, 192, 168, 4, 1);
    IP4_ADDR(&apInfo.gw, 192, 168, 4, 1);
    IP4_ADDR(&apInfo.netmask, 255, 255, 255, 0);
    if (esp_netif_set_ip_info(accessPointNetif, &apInfo) != ESP_OK) return false;
    esp_netif_dns_info_t dnsInfo{};
    dnsInfo.ip.type = ESP_IPADDR_TYPE_V4;
    dnsInfo.ip.u_addr.ip4.addr = apInfo.ip.addr;
    if (esp_netif_set_dns_info(accessPointNetif, ESP_NETIF_DNS_MAIN, &dnsInfo) != ESP_OK) return false;
    uint8_t offerDns = 1;
    if (esp_netif_dhcps_option(accessPointNetif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                              &offerDns, sizeof(offerDns)) != ESP_OK) return false;
    if (esp_netif_dhcps_start(accessPointNetif) != ESP_OK) return false;

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    if (esp_wifi_init(&init) != ESP_OK || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) return false;
    if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, networkEvent, nullptr) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, networkEvent, nullptr) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, networkEvent, nullptr) != ESP_OK) return false;
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) return false;

    wifi_config_t apConfig{};
    std::memcpy(apConfig.ap.ssid, CONFIG_AP_SSID, sizeof(CONFIG_AP_SSID) - 1);
    apConfig.ap.ssid_len = sizeof(CONFIG_AP_SSID) - 1;
    apConfig.ap.channel = 1;
    apConfig.ap.max_connection = 4;
    apConfig.ap.beacon_interval = 100;
    apConfig.ap.dtim_period = 1;
    apConfig.ap.authmode = config.apPassword.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    std::memcpy(apConfig.ap.password, config.apPassword.data(), config.apPassword.size());
    apConfig.ap.pmf_cfg.required = false;
    if (esp_wifi_set_config(WIFI_IF_AP, &apConfig) != ESP_OK) return false;

    if (!config.wifiSsid.empty()) {
        wifi_config_t stationConfig{};
        // Fixed SDK arrays allow a full 32-byte SSID and 64-byte hexadecimal PSK.
        std::memcpy(stationConfig.sta.ssid, config.wifiSsid.data(), config.wifiSsid.size());
        if (config.wifiEnterprise) {
            stationConfig.sta.threshold.authmode = WIFI_AUTH_WPA2_ENTERPRISE;
        } else {
            std::memcpy(stationConfig.sta.password, config.wifiPassword.data(), config.wifiPassword.size());
            stationConfig.sta.threshold.authmode = config.wifiPassword.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
        }
        stationConfig.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        stationConfig.sta.threshold.rssi = -127;
        stationConfig.sta.pmf_cfg.capable = true;
        stationConfig.sta.pmf_cfg.required = false;
        stationConfigured = esp_wifi_set_config(WIFI_IF_STA, &stationConfig) == ESP_OK &&
                            (!config.wifiEnterprise || enableEnterprise(config));
        if (!stationConfigured) {
            ESP_LOGE(kTag, "Station setup failed. Check Wi-Fi settings through the setup AP.");
        }
    }
    if (esp_wifi_start() != ESP_OK) return false;
    // The MCU must stay awake to receive Internet commands while the PC sleeps.
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (xTaskCreate(networkWorker, "network", 6144, nullptr, 2, nullptr) != pdPASS) return false;
    if (xTaskCreate(dnsWorker, "captive_dns", 3072, nullptr, 1, nullptr) != pdPASS) {
        ESP_LOGW(kTag, "Captive DNS unavailable; open http://192.168.4.1 directly.");
    }
    ESP_LOGI(kTag, "Setup AP: %s (%s), http://192.168.4.1", CONFIG_AP_SSID,
             config.apPassword.empty() ? "open until configured" : "password protected");
    return true;
}

// Returns whether the station currently has an IP address.
bool wifiConnected() { return stationConnected.load(); }
// Returns whether the setup access point is running.
bool apActive() { return accessPointActive.load(); }

// Returns the station's IPv4 address as a dotted string, or an empty string when not connected.
std::string stationIp() {
    const in_addr address{stationAddress.load()};
    if (!address.s_addr) return {};
    char output[INET_ADDRSTRLEN]{};
    return inet_ntop(AF_INET, &address, output, sizeof(output)) ? std::string(output) : std::string();
}

// Returns a thread-safe copy of the latest Wi-Fi scan snapshot.
WifiScanSnapshot wifiScanSnapshot() {
    if (!scanMutex) return {};
    xSemaphoreTake(scanMutex, portMAX_DELAY);
    const WifiScanSnapshot snapshot = scanSnapshot;
    xSemaphoreGive(scanMutex);
    return snapshot;
}

// Requests a new Wi-Fi scan unless one is running or a recent result is cached. Returns false if scanning is unavailable.
bool requestWifiScan() {
    if (!scanMutex || !stationStarted.load()) return false;
    xSemaphoreTake(scanMutex, portMAX_DELAY);
    if (scanSnapshot.state == WifiScanState::Scanning ||
        (scanSnapshot.state != WifiScanState::Idle && !elapsed(millisNow(), scanFinishedAt, kScanCacheMs))) {
        xSemaphoreGive(scanMutex);
        return true;
    }
    scanSnapshot = {};
    scanSnapshot.state = WifiScanState::Scanning;
    scanRequested.store(true);
    xSemaphoreGive(scanMutex);
    return true;
}
}  // namespace wakepc
