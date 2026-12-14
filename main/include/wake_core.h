#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Hardware-independent validation and connectivity decisions.
// Keep this module free of Arduino headers so it can be tested on a host PC.
namespace wakepc {

// Fixed-size messages can be copied safely through FreeRTOS queues.
struct WakeResult {
    bool ok;
    char code[40];
    char message[192];
};

struct WakeRequest {
    uint32_t receivedAt;
    bool fromMqtt = true;
};

void setWakeResult(WakeResult& result, bool ok, const char* code, const char* message);

constexpr size_t kMaxEapCredentialBytes = 127;
constexpr size_t kMaxWifiCaBytes = 4096;

struct Config {
    std::string wifiSsid;
    std::string wifiPassword;
    bool wifiEnterprise = false;
    std::string wifiUsername;
    std::string wifiCa;        // Trust anchor carried forward from schema 2.
    std::string wifiServerPin; // SHA-256 learned by the station on first connection.
    std::string apPassword;
    std::string mqttHost;
    std::string mqttUsername;
    std::string mqttPassword;
    std::string mqttCa;
    std::string topicPrefix;
    std::string wakeKey = "SHIFT";
    uint16_t mqttPort = 8883;
    uint16_t keyHoldMs = 100;
    bool mqttTls = true;
};

// Returns an empty string for a valid configuration, otherwise a user-facing error. 
// An empty MQTT host disables MQTT for Wi-Fi-only staged setup. 
// An empty AP password is accepted here for legacy settings; configuration saves require one.
std::string validateConfig(const Config& config);

// The command protocol deliberately accepts exactly the four ASCII bytes "wake".
bool isWakePayload(const uint8_t* payload, size_t length);

// Unsigned subtraction remains correct across millis() wraparound. 
// Call at least once per complete 32-bit millisecond cycle (about 49.7 days).
bool elapsed(uint32_t now, uint32_t since, uint32_t interval);

struct ConnectivityActions {
    bool startAp = false;
    bool connectStation = false;
};

class ConnectivityPolicy {
public:
    static const uint32_t kRetryIntervalMs = 30000;

    ConnectivityPolicy(uint32_t startMs, bool hasWifi);
    ConnectivityActions update(uint32_t now, bool connected);

private:
    uint32_t lastAttemptMs_;
    bool hasWifi_;
    bool wasConnected_ = false;
    bool apRequested_ = false;
    bool stationAttempted_ = false;
};

}  // namespace wakepc
