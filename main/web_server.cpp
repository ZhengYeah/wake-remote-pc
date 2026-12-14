#include "web_server.h"

#include <cstring>
#include <memory>
#include <string>
#include <strings.h>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "app_state.h"
#include "config_store.h"
#include "mqtt_service.h"
#include "network.h"
#include "runtime.h"
#include "settings.h"
#include "usb_wake.h"
#include "wifi_trust.h"

extern const uint8_t portalStart[] asm("_binary_index_html_start");
extern const uint8_t portalEnd[] asm("_binary_index_html_end");

namespace wakepc {
namespace {
constexpr char TAG[] = "portal";
httpd_handle_t server = nullptr;
using JsonPtr = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// Build objects without sending a partial success response on allocation failure.
class JsonObject {
public:
    JsonObject() : value_(cJSON_CreateObject(), cJSON_Delete), valid_(value_ != nullptr) {}
    void text(const char* name, const char* text) {
        if (!value_ || !cJSON_AddStringToObject(value_.get(), name, text ? text : "")) valid_ = false;
    }
    void text(const char* name, const std::string& value) { text(name, value.c_str()); }
    void number(const char* name, double number) {
        if (!value_ || !cJSON_AddNumberToObject(value_.get(), name, number)) valid_ = false;
    }
    void boolean(const char* name, bool boolean) {
        if (!value_ || !cJSON_AddBoolToObject(value_.get(), name, boolean)) valid_ = false;
    }
    void attach(const char* name, cJSON* child) {
        if (!child) { valid_ = false; return; }
        if (!value_ || !cJSON_AddItemToObject(value_.get(), name, child)) {
            cJSON_Delete(child);
            valid_ = false;
        }
    }
    cJSON* get() const { return valid_ ? value_.get() : nullptr; }
    cJSON* release() { return valid_ ? value_.release() : nullptr; }
private:
    JsonPtr value_;
    bool valid_;
};

void headers(httpd_req_t* request) {
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
        "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
        "connect-src 'self'; img-src 'self' data:; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
}

const char* httpStatus(int status) {
    switch (status) {
        case 200: return "200 OK";
        case 202: return "202 Accepted";
        case 400: return "400 Bad Request";
        case 403: return "403 Forbidden";
        case 404: return "404 Not Found";
        case 408: return "408 Request Timeout";
        case 409: return "409 Conflict";
        case 413: return "413 Content Too Large";
        case 415: return "415 Unsupported Media Type";
        case 429: return "429 Too Many Requests";
        case 503: return "503 Service Unavailable";
        case 507: return "507 Insufficient Storage";
        default: return "500 Internal Server Error";
    }
}

esp_err_t sendJson(httpd_req_t* request, int status, const cJSON* object) {
    headers(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    std::unique_ptr<char, decltype(&cJSON_free)> serialized(
        object ? cJSON_PrintUnformatted(object) : nullptr, cJSON_free);
    if (!serialized) {
        httpd_resp_set_status(request, httpStatus(500));
        return httpd_resp_sendstr(request, "{\"message\":\"Unable to allocate response.\"}");
    }
    httpd_resp_set_status(request, httpStatus(status));
    return httpd_resp_sendstr(request, serialized.get());
}

esp_err_t sendMessage(httpd_req_t* request, int status, const char* message, const char* code = "") {
    JsonObject object;
    object.text("message", message);
    if (*code) object.text("code", code);
    return sendJson(request, status, object.get());
}

bool validateMutation(httpd_req_t* request) {
    char token[65]{};
    const size_t length = httpd_req_get_hdr_value_len(request, "X-CSRF-Token");
    bool matches = length == std::strlen(appCsrfToken()) && length < sizeof(token) && length != 0;
    if (matches) {
        matches = httpd_req_get_hdr_value_str(request, "X-CSRF-Token", token, sizeof(token)) == ESP_OK;
        unsigned difference = 0;
        for (size_t i = 0; i < length; ++i) {
            difference |= static_cast<unsigned char>(token[i]) ^
                          static_cast<unsigned char>(appCsrfToken()[i]);
        }
        matches = matches && difference == 0;
    }
    if (!matches) {
        httpd_resp_set_hdr(request, "Connection", "close");
        sendMessage(request, 403, "The setup session expired. Reload the page and try again.", "csrf");
        return false;
    }
    if (restartScheduled()) {
        httpd_resp_set_hdr(request, "Connection", "close");
        sendMessage(request, 409, "The device is restarting. Reconnect after it starts.", "restarting");
        return false;
    }
    return true;
}

// Optional bodies for scan/wake/reboot are drained with the same bounds. 
// This avoids treating a persistent connection's unread body as the next request.
bool readBody(httpd_req_t* request, std::string& body, bool required) {
    if (request->content_len > MAX_CONFIG_BODY_BYTES || (required && !request->content_len)) {
        httpd_resp_set_hdr(request, "Connection", "close");
        sendMessage(request, 413, "Configuration is missing or too large.");
        return false;
    }
    body.assign(request->content_len, '\0');
    size_t received = 0;
    const uint32_t started = millisNow();
    while (received < body.size()) {
        if (elapsed(millisNow(), started, 8000)) {
            httpd_resp_set_hdr(request, "Connection", "close");
            sendMessage(request, 408, "Request body was not received in time.");
            return false;
        }
        const int count = httpd_req_recv(request, &body[received], body.size() - received);
        if (count <= 0) {
            httpd_resp_set_hdr(request, "Connection", "close");
            sendMessage(request, count == HTTPD_SOCK_ERR_TIMEOUT ? 408 : 400,
                        "Request body was not received completely.");
            return false;
        }
        received += static_cast<size_t>(count);
    }
    return true;
}

bool jsonContentType(httpd_req_t* request) {
    char contentType[128]{};
    if (httpd_req_get_hdr_value_len(request, "Content-Type") >= sizeof(contentType) ||
        httpd_req_get_hdr_value_str(request, "Content-Type", contentType, sizeof(contentType)) != ESP_OK) return false;
    char* start = contentType;
    while (*start == ' ' || *start == '\t') ++start;
    char* semicolon = std::strchr(start, ';');
    if (semicolon) *semicolon = '\0';
    char* end = start + std::strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    return strcasecmp(start, "application/json") == 0;
}

esp_err_t getIndex(httpd_req_t* request) {
    headers(request);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    size_t length = static_cast<size_t>(portalEnd - portalStart);
    if (length && portalStart[length - 1] == 0) --length;
    return httpd_resp_send(request, reinterpret_cast<const char*>(portalStart), length);
}

esp_err_t getConfig(httpd_req_t* request) {
    JsonObject object;
    object.text("deviceId", appDeviceId());
    object.text("csrfToken", appCsrfToken());
    object.attach("config", configToJson(appConfig(), false));
    return sendJson(request, 200, object.get());
}

esp_err_t getStatus(httpd_req_t* request) {
    const Config& config = appConfig();
    const UsbDiagnostics usb = usbDiagnostics();
    JsonObject object;
    object.text("deviceId", appDeviceId());
    object.boolean("wifiConnected", wifiConnected());
    const WifiServerTrust trust = wifiServerTrust();
    object.boolean("wifiServerSaved", trust.saved);
    object.boolean("wifiServerChanged", trust.changed);
    object.text("ip", stationIp());
    object.boolean("apActive", apActive());
    object.text("apSsid", CONFIG_AP_SSID);
    object.text("apIp", apActive() ? "192.168.4.1" : "");
    object.boolean("apPasswordSet", !config.apPassword.empty());
    object.boolean("mqttConnected", mqttConnected());
    object.text("mqttState", mqttStateText());
    object.number("mqttError", mqttLastError());
    object.text("commandTopic", config.topicPrefix + "/command");
    object.text("statusTopic", config.topicPrefix + "/status");
    object.text("resultTopic", config.topicPrefix + "/result");
    object.boolean("usbMounted", usb.mounted);
    object.boolean("usbSuspended", usb.suspended);
    object.boolean("usbRemoteWakeEnabled", usb.remoteWakeEnabled);
    object.boolean("usbBusy", usb.busy);
    object.boolean("wakeBusy", usb.busy);
    object.text("lastWake", lastWakeText());
    object.number("uptimeSeconds", static_cast<double>(uptimeSeconds()));
    object.text("csrfToken", appCsrfToken());
    object.boolean("storageReady", configStoreReady());
    object.boolean("restarting", restartScheduled());
    JsonObject diagnostics;
    diagnostics.boolean("initialized", usb.initialized);
    diagnostics.boolean("mounted", usb.mounted);
    diagnostics.boolean("suspended", usb.suspended);
    diagnostics.boolean("remoteWakeEnabled", usb.remoteWakeEnabled);
    diagnostics.boolean("hidReady", usb.hidReady);
    diagnostics.boolean("eventMounted", usb.eventMounted);
    diagnostics.boolean("eventSuspended", usb.eventSuspended);
    diagnostics.boolean("releasePending", usb.releasePending);
    diagnostics.boolean("busy", usb.busy);
    diagnostics.number("mountCount", usb.mountCount);
    diagnostics.number("unmountCount", usb.unmountCount);
    diagnostics.number("suspendCount", usb.suspendCount);
    diagnostics.number("resumeCount", usb.resumeCount);
    diagnostics.number("reportCompleteCount", usb.reportCompleteCount);
    diagnostics.number("reportFailureCount", usb.reportFailureCount);
    diagnostics.number("lastEventMs", usb.lastEventMs);
    diagnostics.text("lastEvent", usb.lastEvent);
    object.attach("usb", diagnostics.release());
    return sendJson(request, 200, object.get());
}

esp_err_t sendWifiScan(httpd_req_t* request) {
    const WifiScanSnapshot scan = wifiScanSnapshot();
    if (scan.state == WifiScanState::Failed) {
        return sendMessage(request, 503,
            "Wi-Fi search could not finish. Wait ten seconds and try again, or enter the network name manually.",
            scan.errorCode);
    }
    const bool scanning = scan.state == WifiScanState::Scanning;
    JsonObject object;
    object.text("state", scanning ? "scanning" : scan.state == WifiScanState::Complete ? "complete" : "idle");
    JsonPtr networks(cJSON_CreateArray(), cJSON_Delete);
    bool valid = networks != nullptr;
    for (size_t i = 0; i < scan.count && i < scan.networks.size() && valid; ++i) {
        JsonObject entry;
        entry.text("ssid", scan.networks[i].ssid);
        entry.number("rssi", scan.networks[i].rssi);
        entry.boolean("open", scan.networks[i].open);
        entry.boolean("enterprise", scan.networks[i].enterprise);
        cJSON* value = entry.release();
        if (!value || !cJSON_AddItemToArray(networks.get(), value)) {
            cJSON_Delete(value);
            valid = false;
        }
    }
    object.attach("networks", valid ? networks.release() : nullptr);
    return sendJson(request, scanning ? 202 : 200, object.get());
}

esp_err_t postScan(httpd_req_t* request) {
    if (!validateMutation(request)) return ESP_FAIL;
    std::string body;
    if (!readBody(request, body, false)) return ESP_FAIL;
    if (!requestWifiScan()) return sendMessage(request, 503, "Unable to start Wi-Fi search. Try again shortly.", "scan_failed");
    return sendWifiScan(request);
}

esp_err_t postConfig(httpd_req_t* request) {
    if (!validateMutation(request)) return ESP_FAIL;
    if (!jsonContentType(request)) {
        httpd_resp_set_hdr(request, "Connection", "close");
        sendMessage(request, 415, "Send configuration as application/json.");
        return ESP_FAIL;
    }
    Config candidate;
    bool forgetServer = false;
    {
        // Release the request buffers before serializing the updated settings for NVS.
        std::string body, error;
        if (!readBody(request, body, true)) return ESP_FAIL;
        JsonPtr document(parseBoundedJson(body.data(), body.size(), error), cJSON_Delete);
        if (!document || !parseConfigUpdate(document.get(), appConfig(), candidate, error)) {
            return sendMessage(request, 400, error.c_str());
        }
        forgetServer = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(document.get(), "forgetWifiServer"));
    }
    // Factory reset can be requested on another task while HTTP reads a body.
    if (restartScheduled()) return sendMessage(request, 409, "The device is restarting.", "restarting");
    // Flash writes can pause both cores. 
    // Reserve the application coordinator before writing so a new key-down cannot start during NVS programming.
    if (!beginSettingsChange()) {
        return sendMessage(request, 409,
            "Wait for the current USB key sequence or settings operation to finish, then try again.", "busy");
    }
    // The first connection can establish trust after the immutable boot config
    // was loaded. Carry that fingerprint into unrelated edits on the same SSID.
    if (!forgetServer && candidate.wifiEnterprise && candidate.wifiSsid == appConfig().wifiSsid &&
        candidate.wifiCa.empty() && candidate.wifiServerPin.empty()) {
        candidate.wifiServerPin = wifiServerTrust().fingerprint;
    }
    if (!appStorageReady() || !saveConfig(candidate)) {
        endSettingsChange();
        return sendMessage(request, 507, "Flash storage did not confirm the save. Restart was not requested.");
    }
    // Start the two-second grace period before returning, 
    // preventing a second HTTP request from writing while the successful response is sent.
    scheduleRestart();
    JsonObject response;
    response.text("message", "Settings saved. Restarting in two seconds. Reconnect to ESP32_Config with the device Wi-Fi password, then open http://192.168.4.1.");
    response.boolean("restarting", true);
    return sendJson(request, 202, response.get());
}

esp_err_t postWake(httpd_req_t* request) {
    if (!validateMutation(request)) return ESP_FAIL;
    std::string body;
    if (!readBody(request, body, false)) return ESP_FAIL;
    WakeResult error{};
    if (!enqueueWake(false, error)) {
        return sendMessage(request, std::strcmp(error.code, "cooldown") == 0 ? 429 : 409,
                           error.message, error.code);
    }
    return sendMessage(request, 202, "Wake command queued. Allow up to 30 seconds for the PC to wake.", "accepted");
}

esp_err_t postReboot(httpd_req_t* request) {
    if (!validateMutation(request)) return ESP_FAIL;
    std::string body;
    if (!readBody(request, body, false)) return ESP_FAIL;
    scheduleRestart();
    return sendMessage(request, 202, "Restarting in two seconds.");
}

esp_err_t notFound(httpd_req_t* request, httpd_err_code_t) {
    if (request->method == HTTP_GET && apActive() && std::strncmp(request->uri, "/api/", 5) != 0) {
        headers(request);
        httpd_resp_set_status(request, "302 Found");
        httpd_resp_set_type(request, "text/plain; charset=utf-8");
        httpd_resp_set_hdr(request, "Location", "http://192.168.4.1/");
        return httpd_resp_sendstr(request, "Open the setup page.");
    }
    return sendMessage(request, 404, "Not found.");
}
}  // namespace

bool beginWebServer() {
    if (server) return true;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 10240;
    config.max_uri_handlers = 10;
    config.max_open_sockets = 4;
    config.max_resp_headers = 12;
    config.recv_wait_timeout = 4;
    config.send_wait_timeout = 4;
    config.lru_purge_enable = true;
    if (httpd_start(&server, &config) != ESP_OK) return false;
    const struct { const char* uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t*); } routes[] = {
        {"/", HTTP_GET, getIndex},
        {"/api/config", HTTP_GET, getConfig},
        {"/api/status", HTTP_GET, getStatus},
        {"/api/wifi/scan", HTTP_GET, sendWifiScan},
        {"/api/wifi/scan", HTTP_POST, postScan},
        {"/api/config", HTTP_POST, postConfig},
        {"/api/wake", HTTP_POST, postWake},
        {"/api/reboot", HTTP_POST, postReboot},
    };
    for (const auto& route : routes) {
        httpd_uri_t handler{};
        handler.uri = route.uri;
        handler.method = route.method;
        handler.handler = route.handler;
        if (httpd_register_uri_handler(server, &handler) != ESP_OK) {
            httpd_stop(server);
            server = nullptr;
            return false;
        }
    }
    if (httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, notFound) != ESP_OK) {
        httpd_stop(server);
        server = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "HTTP configuration and diagnostics available on port 80");
    return true;
}
}  // namespace wakepc
