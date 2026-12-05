#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <string>
#include <time.h>

#include "config_store.h"
#include "mqtt_service.h"
#include "settings.h"
#include "usb_wake.h"
#include "wake_core.h"
#include "web_portal.h"
#include "wifi_scan.h"

using wakepc::Config;
using wakepc::WakeResult;

namespace {
Config config;
Preferences preferences;
WebServer server(80);
DNSServer dns;
wakepc::ConnectivityPolicy connectivity(0, false);
wakepc::WifiScanner wifiScanner;
bool stationConnectPending = false;
QueueHandle_t wakeRequests = nullptr;
QueueHandle_t wakeResults = nullptr;
std::string deviceId;
std::string csrfToken;
bool storageReady = false;
bool apActive = false;
uint32_t lastApAttempt = 0;
bool wifiPreviouslyConnected = false;
bool clockStarted = false;
bool restartScheduled = false;
bool restartNeedsButtonRelease = false;
uint32_t restartScheduledAt = 0;
bool wakeAcceptedBefore = false;
uint32_t lastWakeAcceptedAt = 0;
bool reportWakeToMqtt = false;
std::string lastWake = "No wake command has been sent.";
bool resetButtonHeld = false;
bool resetHandled = false;
uint32_t resetButtonSince = 0;

void headers() {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Content-Type-Options", "nosniff");
  server.sendHeader("X-Frame-Options", "DENY");
  server.sendHeader("Referrer-Policy", "no-referrer");
  server.sendHeader("Content-Security-Policy",
      "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
      "connect-src 'self'; img-src 'self' data:; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
}

void sendJson(int status, const JsonDocument& document) {
  String output;
  serializeJson(document, output);
  headers();
  server.send(status, "application/json; charset=utf-8", output);
}

void sendMessage(int status, const char* message, const char* code = "") {
  StaticJsonDocument<512> document;
  document["message"] = message;
  if (*code) document["code"] = code;
  sendJson(status, document);
}

bool validateMutation() {
  if (server.header("X-CSRF-Token") != csrfToken.c_str()) {
    sendMessage(403, "The setup session expired. Reload the page and try again.", "csrf");
    return false;
  }
  if (restartScheduled) {
    sendMessage(409, "The device is restarting. Reconnect after it starts.", "restarting");
    return false;
  }
  return true;
}

void scheduleRestart(bool waitForButtonRelease = false) {
  restartScheduled = true;
  restartNeedsButtonRelease = waitForButtonRelease;
  restartScheduledAt = millis();
  wakepc::requestMqttShutdown();
}

void rememberWakeResult(const WakeResult& result, bool notifyMqtt) {
  lastWake = std::string(result.code) + ": " + result.message;
  Serial.printf("[USB] %s\n", lastWake.c_str());
  if (notifyMqtt && wakeResults) {
    // Results are best-effort, never retained and never used to retrigger a key.
    xQueueSend(wakeResults, &result, 0);
  }
}

bool requestWake(bool fromMqtt, WakeResult& error) {
  const uint32_t now = millis();
  if (restartScheduled ||
      (wakeAcceptedBefore && !wakepc::elapsed(now, lastWakeAcceptedAt, WAKE_COOLDOWN_MS))) {
    wakepc::setWakeResult(error, false, restartScheduled ? "restarting" : "cooldown", restartScheduled
        ? "Device is restarting." : "Wait at least five seconds between accepted wake commands.");
    return false;
  }
  if (!wakepc::startUsbWake(config, now, error)) return false;
  wakeAcceptedBefore = true;
  lastWakeAcceptedAt = now;
  reportWakeToMqtt = fromMqtt;
  lastWake = "Wake command accepted; waiting for the USB key sequence.";
  return true;
}

void sendWifiScan() {
  if (wifiScanner.state() == wakepc::WifiScanState::Failed) {
    sendMessage(503, "Wi-Fi search could not finish. Wait ten seconds and try again, or enter the network name manually.",
                wifiScanner.errorCode());
    return;
  }
  DynamicJsonDocument document(8192);
  document["state"] = wifiScanner.busy() ? "scanning" :
      wifiScanner.state() == wakepc::WifiScanState::Complete ? "complete" : "idle";
  JsonArray networks = document.createNestedArray("networks");
  for (size_t i = 0; i < wifiScanner.count(); ++i) {
    const auto& network = wifiScanner.network(i);
    JsonObject item = networks.createNestedObject();
    item["ssid"] = network.ssid;
    item["rssi"] = network.rssi;
    item["open"] = network.open;
  }
  sendJson(wifiScanner.busy() ? 202 : 200, document);
}

void installRoutes() {
  const char* collected[] = {"X-CSRF-Token", "Content-Type"};
  server.collectHeaders(collected, 2);
  server.on("/", HTTP_GET, [] {
    headers();
    server.send_P(200, "text/html; charset=utf-8", WEB_PORTAL_HTML);
  });
  server.on("/api/config", HTTP_GET, [] {
    DynamicJsonDocument document(12288);
    document["deviceId"] = deviceId;
    document["csrfToken"] = csrfToken;
    wakepc::configToJson(config, document.createNestedObject("config"), false);
    sendJson(200, document);
  });
  server.on("/api/wifi/scan", HTTP_GET, sendWifiScan);
  server.on("/api/wifi/scan", HTTP_POST, [] {
    if (!validateMutation()) return;
    wifiScanner.start(millis());
    // Resume an interrupted connection attempt as soon as scanning finishes.
    if (wifiScanner.busy() && WiFi.status() != WL_CONNECTED && !config.wifiSsid.empty()) {
      stationConnectPending = true;
    }
    sendWifiScan();
  });
  server.on("/api/status", HTTP_GET, [] {
    StaticJsonDocument<2048> document;
    const bool wifiConnected = WiFi.status() == WL_CONNECTED;
    document["deviceId"] = deviceId;
    document["wifiConnected"] = wifiConnected;
    document["ip"] = wifiConnected ? WiFi.localIP().toString() : "";
    document["apActive"] = apActive;
    document["apSsid"] = CONFIG_AP_SSID;
    document["apIp"] = apActive ? WiFi.softAPIP().toString() : "";
    document["apPasswordSet"] = !config.apPassword.empty();
    document["mqttConnected"] = wakepc::mqttConnected();
    document["mqttState"] = wakepc::mqttStateText();
    document["mqttError"] = wakepc::mqttLastError();
    document["commandTopic"] = config.topicPrefix + "/command";
    document["statusTopic"] = config.topicPrefix + "/status";
    document["resultTopic"] = config.topicPrefix + "/result";
    document["usbMounted"] = wakepc::usbMounted();
    document["usbSuspended"] = wakepc::usbSuspended();
    document["usbRemoteWakeEnabled"] = wakepc::usbRemoteWakeEnabled();
    document["usbBusy"] = wakepc::usbWakeBusy();
    document["wakeBusy"] = document["usbBusy"];  // Compatibility alias.
    document["lastWake"] = lastWake;
    document["uptimeSeconds"] = millis() / 1000;
    document["csrfToken"] = csrfToken;
    sendJson(200, document);
  });
  server.on("/api/config", HTTP_POST, [] {
    if (!validateMutation()) return;
    if (!server.header("Content-Type").startsWith("application/json")) {
      sendMessage(415, "Send configuration as application/json.");
      return;
    }
    if (!server.hasArg("plain") || server.arg("plain").length() > MAX_CONFIG_BODY_BYTES) {
      sendMessage(413, "Configuration is missing or too large.");
      return;
    }
    DynamicJsonDocument document(16384);
    if (deserializeJson(document, server.arg("plain"), DeserializationOption::NestingLimit(3)) ||
        !document.is<JsonObject>()) {
      sendMessage(400, "Configuration must be a valid JSON object.");
      return;
    }
    Config candidate;
    std::string error;
    if (!wakepc::parseConfigUpdate(document.as<JsonObjectConst>(), config, candidate, error)) {
      sendMessage(400, error.c_str());
      return;
    }
    if (!storageReady || !wakepc::saveConfig(preferences, candidate)) {
      sendMessage(507, "Flash storage did not confirm the save. Restart was not requested.");
      return;
    }
    StaticJsonDocument<512> response;
    response["message"] = "Settings saved. Restarting in two seconds. Reconnect to ESP32_Config with the device Wi-Fi password, then open http://192.168.4.1.";
    response["restarting"] = true;
    sendJson(202, response);
    scheduleRestart();
  });
  server.on("/api/wake", HTTP_POST, [] {
    if (!validateMutation()) return;
    WakeResult error{};
    if (!requestWake(false, error)) {
      rememberWakeResult(error, false);
      sendMessage(strcmp(error.code, "cooldown") == 0 ? 429 : 409, error.message, error.code);
      return;
    }
    sendMessage(202, "Wake command accepted. Check the USB result below.", "accepted");
  });
  server.on("/api/reboot", HTTP_POST, [] {
    if (!validateMutation()) return;
    sendMessage(202, "Restarting in two seconds.");
    scheduleRestart();
  });
  // Captive-portal probes are redirected, never used for configuration writes.
  server.onNotFound([] {
    if (apActive && server.method() == HTTP_GET && !server.uri().startsWith("/api/")) {
      server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
      headers();
      server.send(302, "text/plain", "Open the setup page.");
    } else {
      sendMessage(404, "Not found.");
    }
  });
  server.begin();
}

void startAccessPoint() {
  lastApAttempt = millis();
  const IPAddress ip(192, 168, 4, 1);
  const char* password = config.apPassword.empty() ? nullptr : config.apPassword.c_str();
  if (!WiFi.mode(WIFI_AP_STA) ||
      !WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0)) ||
      !WiFi.softAP(CONFIG_AP_SSID, password, 1, 0, 4)) {  // Always broadcast the SSID.
    Serial.println("[Wi-Fi] Setup access point could not start; retrying.");
    return;
  }
  apActive = true;
  dns.start(53, "*", ip);
  Serial.printf("[Setup] Join %s (%s), then open http://192.168.4.1\n", CONFIG_AP_SSID,
                password ? "device Wi-Fi password required" : "open; set a device Wi-Fi password in setup");
}

void pollConnectivity() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  const auto actions = connectivity.update(millis(), connected);
  if (actions.startAp) startAccessPoint();
  if (!apActive && wakepc::elapsed(millis(), lastApAttempt, 5000)) startAccessPoint();
  if (actions.connectStation) stationConnectPending = true;
  if (connected) stationConnectPending = false;
  if (stationConnectPending && !wifiScanner.busy()) {
    stationConnectPending = false;
    WiFi.disconnect(false, false);
    WiFi.setMinSecurity(config.wifiPassword.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK);
    WiFi.begin(config.wifiSsid.c_str(), config.wifiPassword.c_str());
    Serial.println("[Wi-Fi] Trying the saved network.");
  }
  if (connected && !wifiPreviouslyConnected) {
    Serial.printf("[Web] http://%s/\n", WiFi.localIP().toString().c_str());
    if (!clockStarted) {
      configTime(0, 0, "pool.ntp.org", "time.cloudflare.com", "time.google.com");
      clockStarted = true;
    }
  }
  wifiPreviouslyConnected = connected;
}

void pollResetButton() {
  if (digitalRead(RESET_BUTTON_PIN) != LOW) {
    resetButtonHeld = false;
    resetHandled = false;
    return;
  }
  if (!resetButtonHeld) {
    resetButtonHeld = true;
    resetButtonSince = millis();
  }
  if (!resetHandled && wakepc::elapsed(millis(), resetButtonSince, RESET_HOLD_MS)) {
    resetHandled = true;
    if (storageReady && preferences.clear()) {
      Serial.println("[Setup] Settings cleared. Release BOOT; restarting.");
      scheduleRestart(true);
    } else {
      Serial.println("[Setup] Unable to clear flash storage.");
    }
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);  // UART bridge; deliberately separate from the USB keyboard.
  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);
  char id[13];
  snprintf(id, sizeof(id), "%012llx", static_cast<unsigned long long>(ESP.getEfuseMac() & 0xffffffffffffULL));
  deviceId = id;
  config.topicPrefix = std::string("wake-remote-pc/") + id;
  WiFi.persistent(false);  // The application's single NVS record owns credentials.
  WiFi.setHostname((std::string("wakepc-") + id).c_str());
  WiFi.mode(WIFI_STA);  // Start radio entropy before generating the CSRF token.
  WiFi.setAutoReconnect(false);  // Explicit policy controls station retries.
  WiFi.setSleep(false);
  WiFi.disconnect(false, false);

  storageReady = preferences.begin(NVS_NAMESPACE, false);
  // Remove the obsolete login key when upgrading from password-protected firmware.
  if (storageReady && preferences.isKey("access_key") && !preferences.remove("access_key")) {
    Serial.println("[Storage] Unable to remove the unused legacy device key.");
  }
  csrfToken = wakepc::makeRandomHex(16);
  std::string configError;
  const bool hasWifi = storageReady && wakepc::loadConfig(preferences, config, configError);
  if (!configError.empty()) Serial.printf("[Storage] %s\n", configError.c_str());
  connectivity = wakepc::ConnectivityPolicy(millis(), hasWifi);

  Serial.printf("\nWake Remote PC | %s\n", deviceId.c_str());
  Serial.printf("Setup SSID: %s (always available; %s)\n", CONFIG_AP_SSID,
                config.apPassword.empty() ? "open until a device Wi-Fi password is set" : "password protected");
  Serial.println("Web setup: no login required. Hold BOOT 10 seconds while running to reset.");
  if (!wakepc::beginUsbKeyboard(deviceId.c_str())) Serial.println("[USB] Keyboard initialization failed.");
  if (!config.mqttHost.empty()) {
    wakeRequests = xQueueCreate(4, sizeof(wakepc::WakeRequest));
    wakeResults = xQueueCreate(8, sizeof(WakeResult));
    if (wakeRequests && wakeResults) {
      if (!wakepc::beginMqttService(config, deviceId.c_str(), wakeRequests, wakeResults)) {
        Serial.println("[MQTT] Unable to create background task.");
      }
    } else Serial.println("[MQTT] Unable to allocate command queues.");
  }
  installRoutes();
  pollConnectivity();
}

void loop() {
  // USB release timing takes precedence over web handling and network policy.
  wakepc::pollUsbWake(millis());
  WakeResult result;
  if (wakepc::takeUsbWakeResult(result)) {
    rememberWakeResult(result, reportWakeToMqtt);
    reportWakeToMqtt = false;
  }
  // A synchronous HTTP client must never stretch a key press. Only the short
  // key-down/release interval takes priority; waiting for host resume and an
  // idle pending release still allow normal portal access.
  if (wakepc::usbKeyTransitionActive()) {
    delay(2);
    return;
  }
  wifiScanner.poll(millis());
  pollConnectivity();
  if (apActive) dns.processNextRequest();
  server.handleClient();
  pollResetButton();
  if (wakeRequests) {
    wakepc::WakeRequest request;
    if (xQueueReceive(wakeRequests, &request, 0) == pdTRUE) {
      if (wakepc::elapsed(millis(), request.receivedAt, 10000)) {
        wakepc::setWakeResult(result, false, "expired_command", "The queued command expired without sending a key.");
        rememberWakeResult(result, true);
      } else if (!requestWake(true, result)) rememberWakeResult(result, true);
    }
  }
  if (restartScheduled && wakepc::elapsed(millis(), restartScheduledAt, 2000) &&
      (!restartNeedsButtonRelease || digitalRead(RESET_BUTTON_PIN) != LOW)) ESP.restart();
  delay(2);
}
