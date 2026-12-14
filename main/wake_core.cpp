#include "wake_core.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace wakepc {
namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }

bool isHexDigit(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool isAlphaNumeric(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z');
}

bool hasControlCharacter(const std::string& value) {
    for (unsigned char c : value) {
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool validIpv4(const std::string& host) {
    size_t start = 0;
    for (unsigned int octet = 0; octet < 4; ++octet) {
        const size_t end = host.find('.', start);
        const size_t length = (end == std::string::npos ? host.size() : end) - start;
        if (length == 0 || length > 3) return false;
        unsigned int number = 0;
        for (size_t i = start; i < start + length; ++i) {
            if (!isDigit(host[i])) return false;
            number = number * 10 + static_cast<unsigned int>(host[i] - '0');
        }
        if (number > 255) return false;
        if (octet == 3) return end == std::string::npos;
        if (end == std::string::npos) return false;
        start = end + 1;
    }
    return false;
}

bool validBrokerHost(const std::string& host) {
    if (host.empty() || host.size() > 253) return false;

    const bool onlyDigitsAndDots = std::all_of(host.begin(), host.end(), [](char c) {
        return isDigit(c) || c == '.';
    });
    if (onlyDigitsAndDots && host.find('.') != std::string::npos) {
        return validIpv4(host);
    }

    size_t start = 0;
    while (start < host.size()) {
        const size_t dot = host.find('.', start);
        const size_t end = dot == std::string::npos ? host.size() : dot;
        if (end == start || end - start > 63) return false;
        if (!isAlphaNumeric(host[start]) || !isAlphaNumeric(host[end - 1])) return false;
        for (size_t i = start; i < end; ++i) {
            if (!isAlphaNumeric(host[i]) && host[i] != '-') return false;
        }
        if (dot == std::string::npos) return true;
        start = dot + 1;
    }
    return false;  // Includes a trailing dot.
}

bool hasPemCertificate(const std::string& pem) {
    constexpr char begin[] = "-----BEGIN CERTIFICATE-----";
    constexpr char end[] = "-----END CERTIFICATE-----";
    const size_t opening = pem.find(begin);
    if (opening == std::string::npos) return false;
    const size_t body = opening + sizeof(begin) - 1;
    const size_t closing = pem.find(end, body);
    if (closing == std::string::npos || closing == body) return false;
    // This validates only the envelope. 
    // The TLS stack verifies the actual certificate, chain, hostname and validity dates before MQTT can connect.
    for (size_t i = body; i < closing; ++i) {
        if (isAlphaNumeric(pem[i]) || pem[i] == '+' || pem[i] == '/') return true;
    }
    return false;
}

// Legacy schema-2 profiles contain only PEM certificate blocks.
bool hasOnlyPemCertificates(const std::string& pem) {
    constexpr char begin[] = "-----BEGIN CERTIFICATE-----";
    constexpr char end[] = "-----END CERTIFICATE-----";
    constexpr char whitespace[] = " \t\r\n";
    constexpr char bodyChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/= \t\r\n";
    size_t pos = pem.find_first_not_of(whitespace);
    if (pos == std::string::npos) return false;
    while (pos != std::string::npos) {
        if (pem.compare(pos, sizeof(begin) - 1, begin) != 0) return false;
        pos += sizeof(begin) - 1;
        if (pem.compare(pos, 1, "\n") != 0 && pem.compare(pos, 2, "\r\n") != 0) return false;
        const size_t closing = pem.find(end, pos);
        if (closing == std::string::npos || pem.find_first_not_of(whitespace, pos) >= closing ||
            pem.find_first_not_of(bodyChars, pos) != closing || pem[closing - 1] != '\n') {
            return false;
        }
        pos = pem.find_first_not_of(whitespace, closing + sizeof(end) - 1);
    }
    return true;
}

}  // namespace

void setWakeResult(WakeResult& result, bool ok, const char* code, const char* message) {
    result.ok = ok;
    std::snprintf(result.code, sizeof(result.code), "%s", code);
    std::snprintf(result.message, sizeof(result.message), "%s", message);
}

std::string validateConfig(const Config& config) {
    if (config.wifiSsid.empty() || config.wifiSsid.size() > 32 ||
        hasControlCharacter(config.wifiSsid)) {
        return "Wi-Fi SSID must contain 1 to 32 bytes and no control characters.";
    }
    if (config.wifiEnterprise) {
        if (config.wifiUsername.empty() || config.wifiUsername.size() > kMaxEapCredentialBytes ||
            hasControlCharacter(config.wifiUsername)) {
            return "Enterprise Wi-Fi username must contain 1 to 127 bytes and no control characters.";
        }
        if (config.wifiPassword.empty() || config.wifiPassword.size() > kMaxEapCredentialBytes ||
            config.wifiPassword.find('\0') != std::string::npos) {
            return "Enterprise Wi-Fi password must contain 1 to 127 bytes and no null characters.";
        }
        if (!config.wifiCa.empty() && (config.wifiCa.size() > kMaxWifiCaBytes ||
            !hasOnlyPemCertificates(config.wifiCa) || !config.wifiServerPin.empty())) {
            return "Saved enterprise Wi-Fi trust settings are invalid.";
        }
        if (!config.wifiServerPin.empty() && (config.wifiServerPin.size() != 64 ||
            config.wifiServerPin.find_first_not_of("0123456789abcdef") != std::string::npos)) {
            return "Saved enterprise Wi-Fi server fingerprint is invalid.";
        }
    } else {
        if (!config.wifiUsername.empty() || !config.wifiCa.empty() || !config.wifiServerPin.empty()) {
            return "Enterprise Wi-Fi settings require enterprise mode.";
        }
        const size_t passwordLength = config.wifiPassword.size();
        const bool isHexKey = passwordLength == 64 &&
            std::all_of(config.wifiPassword.begin(), config.wifiPassword.end(), isHexDigit);
        if ((!config.wifiPassword.empty() && !isHexKey &&
             (passwordLength < 8 || passwordLength > 63)) ||
            hasControlCharacter(config.wifiPassword)) {
            return "Wi-Fi password must be empty, 8 to 63 bytes, or a 64-digit hexadecimal key.";
        }
    }
    if (!config.apPassword.empty() &&
        (config.apPassword.size() < 8 || config.apPassword.size() > 63 ||
         !std::all_of(config.apPassword.begin(), config.apPassword.end(), [](unsigned char c) {
             return c >= 0x20 && c <= 0x7e;
         }))) {
        return "Device Wi-Fi password must contain 8 to 63 printable ASCII characters.";
    }
    if (config.mqttPort == 0) {
        return "MQTT port must be between 1 and 65535.";
    }
    if (!config.mqttHost.empty() && !validBrokerHost(config.mqttHost)) {
        return "MQTT broker must be a hostname or IPv4 address, without a scheme, path or port.";
    }
    if (config.mqttUsername.size() > 128 || config.mqttPassword.size() > 256 ||
        config.mqttUsername.find('\0') != std::string::npos ||
        config.mqttPassword.find('\0') != std::string::npos) {
        return "MQTT username/password exceed 128/256 bytes or contain a null character.";
    }
    if (config.mqttUsername.empty() && !config.mqttPassword.empty()) {
        return "Enter an MQTT username for the saved/new password, or explicitly clear the MQTT password.";
    }
    if (config.mqttCa.size() > 4096 || config.mqttCa.find('\0') != std::string::npos) {
        return "MQTT CA certificate must be at most 4096 bytes and contain no null characters.";
    }
    if (!config.mqttHost.empty() && config.mqttTls && !hasPemCertificate(config.mqttCa)) {
        return "Paste the broker's trusted CA certificate in PEM format to use TLS.";
    }
    if (config.topicPrefix.empty() || config.topicPrefix.size() > 128 ||
        config.topicPrefix.front() == '/' || config.topicPrefix.back() == '/' ||
        config.topicPrefix.find_first_of("+#") != std::string::npos ||
        hasControlCharacter(config.topicPrefix)) {
        return "MQTT topic prefix must contain 1 to 128 bytes, no wildcards/control characters, and no leading/trailing slash.";
    }
    if (config.wakeKey != "SHIFT" && config.wakeKey != "CTRL" &&
        config.wakeKey != "ALT" && config.wakeKey != "SPACE" &&
        config.wakeKey != "ENTER" && config.wakeKey != "F13") {
        return "Wake key must be SHIFT, CTRL, ALT, SPACE, ENTER or F13.";
    }
    if (config.keyHoldMs < 20 || config.keyHoldMs > 500) {
        return "Key hold duration must be between 20 and 500 milliseconds.";
    }
    return std::string();
}

bool isWakePayload(const uint8_t* payload, size_t length) {
    return payload != nullptr && length == 4 && std::memcmp(payload, "wake", 4) == 0;
}

bool elapsed(uint32_t now, uint32_t since, uint32_t interval) {
    return static_cast<uint32_t>(now - since) >= interval;
}

ConnectivityPolicy::ConnectivityPolicy(uint32_t startMs, bool hasWifi)
    : lastAttemptMs_(startMs), hasWifi_(hasWifi) {}

ConnectivityActions ConnectivityPolicy::update(uint32_t now, bool connected) {
    ConnectivityActions actions;
    // Keep setup reachable at its fixed AP address throughout station retries and healthy connections. 
    // The caller retries any failed AP start.
    if (!apRequested_) {
        actions.startAp = true;
        apRequested_ = true;
    }
    if (connected) {
        wasConnected_ = true;
        return actions;
    }

    if (wasConnected_) {
        wasConnected_ = false;
        stationAttempted_ = false;
    }

    if (!hasWifi_) return actions;

    if (!stationAttempted_ || elapsed(now, lastAttemptMs_, kRetryIntervalMs)) {
        actions.connectStation = true;
        lastAttemptMs_ = now;
        stationAttempted_ = true;
    }
    return actions;
}

}  // namespace wakepc
