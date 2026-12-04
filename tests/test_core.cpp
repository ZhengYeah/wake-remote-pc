#include "wake_core.h"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

unsigned int checks = 0;

void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(EXIT_FAILURE);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

wakepc::Config validConfig() {
    wakepc::Config config;
    config.wifiSsid = "Home Wi-Fi";
    config.wifiPassword = "correct horse battery staple";
    config.topicPrefix = "wake-remote-pc/123456";
    config.mqttHost = "mqtt.example.com";
    config.mqttUsername = "device-123456";
    config.mqttPassword = "broker-secret";
    config.mqttTls = false;
    config.mqttPort = 1883;
    return config;
}

void testCommandAndTimers() {
    const uint8_t wake[] = {'w', 'a', 'k', 'e'};
    CHECK(wakepc::isWakePayload(wake, sizeof(wake)));
    CHECK(!wakepc::isWakePayload(nullptr, 4));
    CHECK(!wakepc::isWakePayload(wake, 3));
    CHECK(!wakepc::isWakePayload(reinterpret_cast<const uint8_t*>("wake\n"), 5));
    CHECK(!wakepc::isWakePayload(reinterpret_cast<const uint8_t*>("WAKE"), 4));
    CHECK(!wakepc::isWakePayload(reinterpret_cast<const uint8_t*>("{\"cmd\":\"wake\"}"), 14));
    CHECK(!wakepc::isWakePayload(reinterpret_cast<const uint8_t*>("wake\0"), 5));
    CHECK(!wakepc::elapsed(4999, 0, 5000));
    CHECK(wakepc::elapsed(5000, 0, 5000));
    const uint32_t nearWrap = std::numeric_limits<uint32_t>::max() - 1000;
    CHECK(!wakepc::elapsed(static_cast<uint32_t>(nearWrap + 4999), nearWrap, 5000));
    CHECK(wakepc::elapsed(static_cast<uint32_t>(nearWrap + 5000), nearWrap, 5000));
    CHECK(wakepc::elapsed(100, 100, 0));
}

void testValidation() {
    const auto good = validConfig();
    CHECK(wakepc::validateConfig(good).empty());
    auto config = good;
    config.mqttHost.clear();
    config.mqttCa.clear();
    config.mqttTls = true;
    CHECK(wakepc::validateConfig(config).empty());  // Wi-Fi-only staged provisioning.

    config = good;
    config.wifiSsid.clear();
    CHECK(!wakepc::validateConfig(config).empty());
    config.wifiSsid = std::string(32, 'x');
    CHECK(wakepc::validateConfig(config).empty());
    config.wifiSsid.push_back('x');
    CHECK(!wakepc::validateConfig(config).empty());
    config.wifiSsid = std::string("valid\0truncated", 15);
    CHECK(!wakepc::validateConfig(config).empty());

    config = good;
    for (const auto length : {0u, 8u, 63u}) {
        config.wifiPassword = std::string(length, 'p');
        CHECK(wakepc::validateConfig(config).empty());
    }
    for (const auto length : {1u, 7u, 64u, 65u}) {
        config.wifiPassword = std::string(length, 'p');
        CHECK(!wakepc::validateConfig(config).empty());
    }
    config.wifiPassword = std::string(64, 'a');
    CHECK(wakepc::validateConfig(config).empty());
    config.wifiPassword[12] = '\0';
    CHECK(!wakepc::validateConfig(config).empty());

    config = good;
    for (const char* host : {"mqtt", "broker.home.arpa", "192.168.1.10", "my-broker.example.com"}) {
        config.mqttHost = host;
        CHECK(wakepc::validateConfig(config).empty());
    }
    for (const char* host : {"mqtt://broker", "broker:1883", "broker/path", "broker\n", " broker",
                             "broker.", ".broker", "broker..example", "-broker.example", "broker-.example",
                             "invalid_host", "256.1.2.3", "192.168.1", "192.168.1.2.3", "1..2.3"}) {
        config.mqttHost = host;
        CHECK(!wakepc::validateConfig(config).empty());
    }
    config.mqttHost = std::string(64, 'a') + ".example";
    CHECK(!wakepc::validateConfig(config).empty());
    config = good;
    config.mqttPort = 0;
    CHECK(!wakepc::validateConfig(config).empty());
    config = good;
    config.mqttTls = true;
    CHECK(!wakepc::validateConfig(config).empty());
    config.mqttCa = "-----BEGIN CERTIFICATE-----\nYWJjZA==\n-----END CERTIFICATE-----\n";
    CHECK(wakepc::validateConfig(config).empty());  // Envelope only; TLS verifies X.509.
    config.mqttCa = "-----END CERTIFICATE-----\nYWJjZA==\n-----BEGIN CERTIFICATE-----\n";
    CHECK(!wakepc::validateConfig(config).empty());
    config.mqttCa = "-----BEGIN CERTIFICATE-----\n \n-----END CERTIFICATE-----\n";
    CHECK(!wakepc::validateConfig(config).empty());
    config.mqttCa = std::string(4097, 'x');
    CHECK(!wakepc::validateConfig(config).empty());

    config = good;
    for (const char* topic : {"", "/device", "device/", "device/+", "device/#", "device\ncommand"}) {
        config.topicPrefix = topic;
        CHECK(!wakepc::validateConfig(config).empty());
    }
    config.topicPrefix = std::string(128, 'a');
    CHECK(wakepc::validateConfig(config).empty());
    config.topicPrefix.push_back('a');
    CHECK(!wakepc::validateConfig(config).empty());

    config = good;
    config.mqttUsername = std::string(129, 'a');
    CHECK(!wakepc::validateConfig(config).empty());
    config = good;
    config.mqttPassword = std::string(257, 'a');
    CHECK(!wakepc::validateConfig(config).empty());
    config.mqttPassword = std::string("key\0tail", 8);
    CHECK(!wakepc::validateConfig(config).empty());
    config = good;
    config.mqttUsername.clear();
    CHECK(!wakepc::validateConfig(config).empty());  // A password must never be silently omitted.
    config.mqttPassword.clear();
    CHECK(wakepc::validateConfig(config).empty());  // Explicitly anonymous MQTT remains valid.
    config = good;
    config.wakeKey = "A";
    CHECK(!wakepc::validateConfig(config).empty());
    for (const char* key : {"SHIFT", "CTRL", "ALT", "SPACE", "ENTER", "F13"}) {
        config.wakeKey = key;
        CHECK(wakepc::validateConfig(config).empty());
    }
    for (const char* key : {"shift", "", "CTRL+ALT+DELETE", "F13\n"}) {
        config.wakeKey = key;
        CHECK(!wakepc::validateConfig(config).empty());
    }
    config = good;
    for (const uint16_t hold : {20, 100, 500}) {
        config.keyHoldMs = hold;
        CHECK(wakepc::validateConfig(config).empty());
    }
    for (const uint16_t hold : {0, 19, 501, 65535}) {
        config.keyHoldMs = hold;
        CHECK(!wakepc::validateConfig(config).empty());
    }
}

void testConnectivity() {
    wakepc::ConnectivityPolicy unconfigured(0, false);
    auto actions = unconfigured.update(0, false);
    CHECK(actions.startAp && !actions.stopAp && !actions.connectStation);
    actions = unconfigured.update(60000, false);
    CHECK(!actions.startAp && !actions.stopAp && !actions.connectStation);

    wakepc::ConnectivityPolicy policy(100, true);
    actions = policy.update(100, false);
    CHECK(actions.connectStation && !actions.startAp && !actions.stopAp);
    actions = policy.update(30099, false);
    CHECK(!actions.connectStation && !actions.startAp && !actions.stopAp);
    actions = policy.update(30100, false);
    CHECK(actions.connectStation && actions.startAp && !actions.stopAp);
    actions = policy.update(60100, false);
    CHECK(actions.connectStation && !actions.startAp && !actions.stopAp);
    actions = policy.update(60101, true);
    CHECK(!actions.connectStation && !actions.startAp && actions.stopAp);
    actions = policy.update(120000, true);
    CHECK(!actions.connectStation && !actions.startAp && !actions.stopAp);

    // A long healthy connection must not make the next brief outage open AP.
    actions = policy.update(500000, false);
    CHECK(actions.connectStation && !actions.startAp && !actions.stopAp);
    actions = policy.update(529999, false);
    CHECK(!actions.connectStation && !actions.startAp && !actions.stopAp);
    actions = policy.update(530000, false);
    CHECK(actions.connectStation && actions.startAp && !actions.stopAp);
    actions = policy.update(530001, true);
    CHECK(actions.stopAp && !actions.startAp && !actions.connectStation);

    // Successful association at the fallback boundary never starts a needless AP.
    wakepc::ConnectivityPolicy quick(0, true);
    CHECK(quick.update(0, false).connectStation);
    actions = quick.update(30000, true);
    CHECK(!actions.startAp && !actions.stopAp && !actions.connectStation);
    actions = quick.update(40000, false);
    CHECK(actions.connectStation && !actions.startAp);
    actions = quick.update(45000, true);
    CHECK(!actions.startAp && !actions.stopAp);
    actions = quick.update(100000, false);
    CHECK(actions.connectStation && !actions.startAp);
    actions = quick.update(129999, false);
    CHECK(!actions.startAp);
    actions = quick.update(130000, false);
    CHECK(actions.startAp);
}

void testConnectivityWraparound() {
    const uint32_t start = std::numeric_limits<uint32_t>::max() - 9999;
    wakepc::ConnectivityPolicy policy(start, true);
    CHECK(policy.update(start, false).connectStation);
    auto actions = policy.update(static_cast<uint32_t>(start + 29999), false);
    CHECK(!actions.startAp && !actions.connectStation);
    actions = policy.update(static_cast<uint32_t>(start + 30000), false);
    CHECK(actions.startAp && actions.connectStation);
    actions = policy.update(static_cast<uint32_t>(start + 30001), true);
    CHECK(actions.stopAp);
    actions = policy.update(static_cast<uint32_t>(start + 35000), false);
    CHECK(actions.connectStation && !actions.startAp);
    actions = policy.update(static_cast<uint32_t>(start + 65000), false);
    CHECK(actions.startAp && actions.connectStation);
}

}  // namespace

int main() {
    testCommandAndTimers();
    testValidation();
    testConnectivity();
    testConnectivityWraparound();
    std::cout << "PASS: " << checks << " portable-core checks (validation, HID settings, commands, connectivity, timers).\n";
    return EXIT_SUCCESS;
}
