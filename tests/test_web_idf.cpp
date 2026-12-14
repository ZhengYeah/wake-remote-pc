#include "web_server.h"
#include "config_store.h"
#include "network.h"
#include "wifi_trust.h"
#include "usb_wake.h"
#include "esp_http_server.h"
#include "nvs.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

asm(".section .rodata\n"
    ".global _binary_index_html_start\n_binary_index_html_start:\n"
    ".asciz \"<html>test portal</html>\"\n"
    ".global _binary_index_html_end\n_binary_index_html_end:\n"
    ".text\n");

namespace {
unsigned checks = 0;
void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(expression) check((expression), #expression, __LINE__)
using JsonPtr = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
wakepc::Config configuration;
wakepc::WifiServerTrust serverTrust;
bool restarting = false;
bool settingsChanging = false;
bool settingsChangeBlocked = false;
bool queueAccepts = true;
unsigned queued = 0;
constexpr char token[] = "0123456789abcdef0123456789abcdef";

httpd_req_t request(const char* uri, httpd_method_t method = HTTP_GET, const std::string& body = "") {
    httpd_req_t value;
    value.uri = uri;
    value.method = method;
    value.body = body;
    value.content_len = body.size();
    value.headers["X-CSRF-Token"] = token;
    value.headers["Content-Type"] = "application/json; charset=utf-8";
    return value;
}

void dispatch(httpd_req_t& request) {
    for (const auto& route : fake_http::routes) {
        if (route.method == request.method && std::strcmp(route.uri, request.uri) == 0) {
            route.handler(&request);
            return;
        }
    }
    CHECK(fake_http::notFound != nullptr);
    fake_http::notFound(&request, HTTPD_404_NOT_FOUND);
}

std::string updateBody() {
    JsonPtr update(wakepc::configToJson(configuration, false), cJSON_Delete);
    CHECK(update != nullptr);
    cJSON_AddStringToObject(update.get(), "wifiPassword", "");
    cJSON_AddStringToObject(update.get(), "mqttPassword", "");
    cJSON_AddStringToObject(update.get(), "apPassword", "");
    cJSON_AddBoolToObject(update.get(), "clearWifiPassword", false);
    cJSON_AddBoolToObject(update.get(), "clearMqttPassword", false);
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(update.get()), cJSON_free);
    CHECK(text != nullptr);
    return text.get();
}
}  // namespace

namespace wakepc {
const Config& appConfig() { return configuration; }
const char* appDeviceId() { return "001122334455"; }
const char* appCsrfToken() { return token; }
bool appStorageReady() { return configStoreReady(); }
bool restartScheduled() { return restarting; }
bool beginSettingsChange() {
    if (restarting || settingsChanging || settingsChangeBlocked) return false;
    settingsChanging = true;
    return true;
}
void endSettingsChange() { settingsChanging = false; }
bool scheduleRestart(bool) { restarting = true; return true; }
std::string lastWakeText() { return "No wake command has been sent."; }
bool enqueueWake(bool fromMqtt, WakeResult& error) {
    CHECK(!fromMqtt);
    if (!queueAccepts) {
        setWakeResult(error, false, "cooldown", "Wait 30 seconds.");
        return false;
    }
    ++queued;
    return true;
}
bool wifiConnected() { return true; }
WifiServerTrust wifiServerTrust() { return serverTrust; }
bool apActive() { return true; }
std::string stationIp() { return "192.168.1.23"; }
WifiScanSnapshot wifiScanSnapshot() {
    WifiScanSnapshot scan;
    scan.state = WifiScanState::Complete;
    scan.networks[0] = {"Office", -50, false, true};
    scan.count = 1;
    return scan;
}
bool requestWifiScan() { return true; }
bool mqttConnected() { return true; }
const char* mqttStateText() { return "Connected"; }
int mqttLastError() { return 0; }
UsbDiagnostics usbDiagnostics() {
    UsbDiagnostics d{};
    d.initialized = true;
    d.mounted = true;
    d.suspended = true;
    d.remoteWakeEnabled = true;
    d.eventMounted = true;
    d.eventSuspended = true;
    d.mountCount = 1;
    d.suspendCount = 3;
    d.resumeCount = 2;
    d.lastEventMs = 120000;
    d.lastEvent = "suspend";
    return d;
}
}  // namespace wakepc

int main() {
    configuration.wifiSsid = "Home network";
    configuration.wifiPassword = "home-password";
    configuration.apPassword = "device-password";
    configuration.mqttHost = "mqtt.example.com";
    configuration.mqttTls = false;
    configuration.mqttPort = 1883;
    configuration.mqttUsername = "broker-user";
    configuration.mqttPassword = "broker-password";
    configuration.topicPrefix = "wake/test";
    std::string error;
    CHECK(wakepc::initConfigStore(error));
    CHECK(wakepc::saveConfig(configuration));
    CHECK(wakepc::beginWebServer());

    auto get = request("/api/config");
    dispatch(get);
    CHECK(get.status == "200 OK");
    CHECK(get.responseHeaders["Cache-Control"] == "no-store");
    CHECK(get.responseHeaders["X-Frame-Options"] == "DENY");
    CHECK(get.response.find("home-password") == std::string::npos);
    CHECK(get.response.find("device-password") == std::string::npos);
    CHECK(get.response.find("broker-password") == std::string::npos);
    JsonPtr configJson(cJSON_Parse(get.response.c_str()), cJSON_Delete);
    CHECK(configJson != nullptr);
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(configJson.get(), "csrfToken")));

    auto scan = request("/api/wifi/scan");
    dispatch(scan);
    JsonPtr scanJson(cJSON_Parse(scan.response.c_str()), cJSON_Delete);
    const cJSON* office = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(scanJson.get(), "networks"), 0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(office, "enterprise")));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(office, "open")));

    auto status = request("/api/status");
    dispatch(status);
    JsonPtr statusJson(cJSON_Parse(status.response.c_str()), cJSON_Delete);
    CHECK(statusJson != nullptr);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(statusJson.get(), "usbSuspended")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(statusJson.get(), "usbRemoteWakeEnabled")));
    CHECK(cJSON_GetObjectItemCaseSensitive(statusJson.get(), "uptimeSeconds")->valuedouble == 123456);
    const cJSON* usb = cJSON_GetObjectItemCaseSensitive(statusJson.get(), "usb");
    CHECK(cJSON_IsObject(usb));
    CHECK(cJSON_GetObjectItemCaseSensitive(usb, "suspendCount")->valueint == 3);
    CHECK(std::string(cJSON_GetObjectItemCaseSensitive(usb, "lastEvent")->valuestring) == "suspend");

    for (const char* path : {"/api/config", "/api/wake", "/api/reboot", "/api/wifi/scan"}) {
        auto forbidden = request(path, HTTP_POST, "{}");
        forbidden.headers["X-CSRF-Token"] = "wrong-token";
        dispatch(forbidden);
        CHECK(forbidden.status == "403 Forbidden");
        CHECK(forbidden.bytesRead == 0);
        CHECK(forbidden.responseHeaders["Connection"] == "close");
    }
    CHECK(queued == 0 && !restarting);

    auto oversize = request("/api/config", HTTP_POST, "{}");
    oversize.content_len = 10001;
    dispatch(oversize);
    CHECK(oversize.status == "413 Content Too Large");
    CHECK(oversize.bytesRead == 0);
    auto mime = request("/api/config", HTTP_POST, updateBody());
    mime.headers["Content-Type"] = "application/jsonp";
    dispatch(mime);
    CHECK(mime.status == "415 Unsupported Media Type");
    CHECK(mime.bytesRead == 0);
    auto timeout = request("/api/config", HTTP_POST, updateBody());
    timeout.timeout = true;
    dispatch(timeout);
    CHECK(timeout.status == "408 Request Timeout");
    CHECK(!restarting);
    for (const char* bad : {"{} trailing", "{\"mqttPort\":1883,\"mqttPort\":8883}", "{\"wifiSsid\":\"x\\u0000hidden\"}"}) {
        auto malformed = request("/api/config", HTTP_POST, bad);
        dispatch(malformed);
        CHECK(malformed.status == "400 Bad Request");
        CHECK(!restarting);
    }

    auto wake = request("/api/wake", HTTP_POST, "{}");
    dispatch(wake);
    CHECK(wake.status == "202 Accepted");
    CHECK(wake.response.find("Allow up to 30 seconds for the PC to wake") != std::string::npos);
    CHECK(queued == 1);
    queueAccepts = false;
    wake = request("/api/wake", HTTP_POST, "{}");
    dispatch(wake);
    CHECK(wake.status == "429 Too Many Requests");
    CHECK(queued == 1);

    settingsChangeBlocked = true;  // A HID key sequence still owns the coordinator.
    const std::string beforeBlockedSave = fake_nvs::values["config"];
    auto blockedSave = request("/api/config", HTTP_POST, updateBody());
    dispatch(blockedSave);
    CHECK(blockedSave.status == "409 Conflict");
    CHECK(fake_nvs::values["config"] == beforeBlockedSave);
    CHECK(!settingsChanging && !restarting);
    settingsChangeBlocked = false;

    fake_nvs::writeError = ESP_FAIL;
    auto saveFailure = request("/api/config", HTTP_POST, updateBody());
    dispatch(saveFailure);
    CHECK(saveFailure.status == "507 Insufficient Storage");
    CHECK(!restarting);
    CHECK(!settingsChanging);
    fake_nvs::writeError = ESP_OK;
    auto save = request("/api/config", HTTP_POST, updateBody());
    dispatch(save);
    CHECK(save.status == "202 Accepted");
    CHECK(restarting);
    CHECK(settingsChanging);  // Keep wake requests gated until reboot.
    wakepc::Config loaded;
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(loaded.wifiPassword == configuration.wifiPassword);
    auto whileRebooting = request("/api/wake", HTTP_POST, "{}");
    dispatch(whileRebooting);
    CHECK(whileRebooting.status == "409 Conflict");
    CHECK(queued == 1);

    // A pin learned since boot must survive a portal save of unrelated settings.
    restarting = false;
    settingsChanging = false;
    configuration.wifiEnterprise = true;
    configuration.wifiUsername = "alice";
    serverTrust = {std::string(64, 'a'), true, true};
    status = request("/api/status");
    dispatch(status);
    statusJson.reset(cJSON_Parse(status.response.c_str()));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(statusJson.get(), "wifiServerSaved")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(statusJson.get(), "wifiServerChanged")));
    CHECK(status.response.find(serverTrust.fingerprint) == std::string::npos);
    save = request("/api/config", HTTP_POST, updateBody());
    dispatch(save);
    CHECK(save.status == "202 Accepted");
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(loaded.wifiServerPin == serverTrust.fingerprint);

    restarting = false;
    settingsChanging = false;
    JsonPtr forget(cJSON_Parse(updateBody().c_str()), cJSON_Delete);
    cJSON_AddBoolToObject(forget.get(), "forgetWifiServer", true);
    cJSON_ReplaceItemInObjectCaseSensitive(forget.get(), "wifiPassword", cJSON_CreateString("fresh-password"));
    std::unique_ptr<char, decltype(&cJSON_free)> body(cJSON_PrintUnformatted(forget.get()), cJSON_free);
    save = request("/api/config", HTTP_POST, body.get());
    dispatch(save);
    CHECK(save.status == "202 Accepted");
    CHECK(wakepc::loadConfig(loaded, error));
    CHECK(loaded.wifiServerPin.empty());

    // Factory reset wins even if a previously started save finishes its body.
    restarting = false;
    settingsChanging = false;
    CHECK(wakepc::resetConfig());
    auto afterReset = request("/api/config", HTTP_POST, updateBody());
    dispatch(afterReset);
    CHECK(afterReset.status == "507 Insufficient Storage");
    CHECK(fake_nvs::values.empty());
    CHECK(!restarting);

    auto captive = request("/generate_204");
    dispatch(captive);
    CHECK(captive.status == "302 Found");
    CHECK(captive.responseHeaders["Location"] == "http://192.168.4.1/");
    auto unknownApi = request("/api/missing");
    dispatch(unknownApi);
    CHECK(unknownApi.status == "404 Not Found");
    std::cout << "PASS: " << checks << " native HTTP checks (schema, CSRF, bounded requests, queued wake, save/reset).\n";
}
