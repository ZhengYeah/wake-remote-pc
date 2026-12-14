#include "app_state.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "driver/gpio.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "config_store.h"
#include "mqtt_service.h"
#include "network.h"
#include "runtime.h"
#include "settings.h"
#include "usb_wake.h"
#include "web_server.h"

namespace wakepc {
namespace {
constexpr const char* TAG = "wakepc";
Config settings;
std::string deviceId;
std::string csrfToken;
QueueHandle_t wakeRequests = nullptr;
QueueHandle_t wakeResults = nullptr;
SemaphoreHandle_t appMutex = nullptr;
std::atomic<bool> restarting{false};
bool waitForResetRelease = false;
uint32_t restartAt = 0;
std::string lastResult = "No wake command has been sent.";
bool storageReady = false;
bool settingsChangeActive = false;  // Protected by appMutex.
bool wakeAcceptedBefore = false;
uint32_t lastAcceptedAt = 0;
bool reportToMqtt = false;
bool resetPinReady = false;

// Remember the last wake result for /api/status and MQTT.
void rememberResult(const WakeResult& result, bool notifyMqtt) {
    const std::string text = std::string(result.code) + ": " + result.message;
    xSemaphoreTake(appMutex, portMAX_DELAY);
    lastResult = text;
    xSemaphoreGive(appMutex);
    ESP_LOGI(TAG, "Wake result: %s", text.c_str());
    if (notifyMqtt && xQueueSend(wakeResults, &result, 0) != pdTRUE) {
        ESP_LOGW(TAG, "MQTT result queue full; result remains available in /api/status");
    }
}
// Return true if the request is accepted and will be processed.
bool acceptRequest(const WakeRequest& request, WakeResult& error) {
    const uint32_t now = millisNow();
    xSemaphoreTake(appMutex, portMAX_DELAY);
    bool accepted = false;
    if (restarting.load()) {
        setWakeResult(error, false, "restarting", "Device is restarting.");
    } else if (settingsChangeActive) {
        setWakeResult(error, false, "busy", "Settings are being saved. Try again after the device restarts.");
    } else if (elapsed(now, request.receivedAt, 10000)) {
        setWakeResult(error, false, "expired_command", "The queued command expired without sending a key.");
    } else if (wakeAcceptedBefore && !elapsed(now, lastAcceptedAt, WAKE_COOLDOWN_MS)) {
        setWakeResult(error, false, "cooldown", "Wait at least 30 seconds between accepted wake commands.");
    } else if (startUsbWake(settings, now, error)) {
        wakeAcceptedBefore = true;
        lastAcceptedAt = now;
        reportToMqtt = request.fromMqtt;
        lastResult = "Wake command accepted. Wait 30 seconds for the PC to wake up.";
        accepted = true;
    }
    xSemaphoreGive(appMutex);
    return accepted;
}

// Preprocessor. Only complied if CONFIG_WAKE_RESET_GPIO is set to a valid GPIO number in sdkconfig.
void configureResetButton() {
#if CONFIG_WAKE_RESET_GPIO >= 0
    const gpio_num_t pin = static_cast<gpio_num_t>(CONFIG_WAKE_RESET_GPIO);
    if (!GPIO_IS_VALID_GPIO(pin) || pin == GPIO_NUM_19 || pin == GPIO_NUM_20) {
        ESP_LOGW(TAG, "Factory reset GPIO invalid or conflicts with native USB; button disabled");
        return;
    }
    gpio_config_t cfg{};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    resetPinReady = gpio_config(&cfg) == ESP_OK;
#endif
}

bool resetButtonDown() {
#if CONFIG_WAKE_RESET_GPIO >= 0
    return resetPinReady && gpio_get_level(static_cast<gpio_num_t>(CONFIG_WAKE_RESET_GPIO)) == 0;
#else
    return false;
#endif
}

// Poll the factory reset button and clear settings if held for 10 seconds.
void pollResetButton(uint32_t now) {
    static bool held = false;
    static bool handled = false;
    static uint32_t heldSince = 0;
    if (!resetButtonDown()) {
        held = false;
        handled = false;
        return;
    }
    if (!held) { held = true; heldSince = now; }
    // Defer flash writes during a key transition; release takes precedence.
    if (!handled && !restarting.load() && elapsed(now, heldSince, RESET_HOLD_MS) && beginSettingsChange()) {
        handled = true;
        if (resetConfig()) {
            ESP_LOGI(TAG, "Settings cleared. Release BOOT to restart.");
            scheduleRestart(true);
        } else {
            endSettingsChange();
            ESP_LOGE(TAG, "Failed to clear application settings; no restart scheduled");
        }
    }
}

// Task that coordinates USB wake, reset button, and restart timing.
void coordinator() {
    bool usbDetached = false;
    uint32_t detachedAt = 0;
    for (;;) {
        const uint32_t now = millisNow();
        if (!usbDetached) pollUsbWake(now);
        WakeResult result{};
        if (takeUsbWakeResult(result)) {
            rememberResult(result, reportToMqtt);
            reportToMqtt = false;
        }

        WakeRequest request{};
        if (xQueueReceive(wakeRequests, &request, 0) == pdTRUE && !acceptRequest(request, result)) {
            rememberResult(result, request.fromMqtt);
        }
        pollResetButton(now);

        if (restarting.load() && !usbKeyTransitionActive()) {
            xSemaphoreTake(appMutex, portMAX_DELAY);
            // A different task may have scheduled the restart after this loop's
            // initial timestamp. Sample after reading its protected timestamp.
            const bool timeReady = elapsed(millisNow(), restartAt, 2000);
            const bool buttonReady = !waitForResetRelease || !resetButtonDown();
            xSemaphoreGive(appMutex);
            if (timeReady && buttonReady) {
                if (!usbDetached) {
                    // A bounded sequence may have ended with key-up pending.
                    // Explicit removal retires that HID device at the host;
                    // plain esp_restart must not silently discard the obligation.
                    if (disconnectUsbForRestart()) {
                        usbDetached = true;
                        detachedAt = millisNow();
                    }
                } else if (elapsed(millisNow(), detachedAt, 100)) {
                    esp_restart();
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}
}

const Config& appConfig() { return settings; }
const char* appDeviceId() { return deviceId.c_str(); }
const char* appCsrfToken() { return csrfToken.c_str(); }
bool appStorageReady() { return storageReady; }
bool restartScheduled() { return restarting.load(); }

bool enqueueWake(bool fromMqtt, WakeResult& error) {
    if (restarting.load()) {
        setWakeResult(error, false, "restarting", "Device is restarting.");
        return false;
    }
    const WakeRequest request{millisNow(), fromMqtt};
    if (!wakeRequests || xQueueSend(wakeRequests, &request, 0) != pdTRUE) {
        setWakeResult(error, false, "busy", "Another wake command is pending.");
        return false;
    }
    return true;
}

bool beginSettingsChange() {
    xSemaphoreTake(appMutex, portMAX_DELAY);
    const bool allowed = !restarting.load() && !settingsChangeActive && !usbWakeBusy();
    if (allowed) settingsChangeActive = true;
    xSemaphoreGive(appMutex);
    return allowed;
}

void endSettingsChange() {
    xSemaphoreTake(appMutex, portMAX_DELAY);
    settingsChangeActive = false;
    xSemaphoreGive(appMutex);
}

bool scheduleRestart(bool waitForButtonRelease) {
    xSemaphoreTake(appMutex, portMAX_DELAY);
    if (restarting.load()) {
        xSemaphoreGive(appMutex);
        return false;
    }
    restartAt = millisNow();
    waitForResetRelease = waitForButtonRelease;
    restarting.store(true);
    xSemaphoreGive(appMutex);
    requestMqttShutdown();
    return true;
}

std::string lastWakeText() {
    xSemaphoreTake(appMutex, portMAX_DELAY);
    std::string copy = lastResult;
    xSemaphoreGive(appMutex);
    return copy;
}
}

// Main entry point. Initializes the application and starts the coordinator task.
extern "C" void app_main() {
    using namespace wakepc;
    appMutex = xSemaphoreCreateMutex();
    wakeRequests = xQueueCreate(4, sizeof(WakeRequest));
    wakeResults = xQueueCreate(8, sizeof(WakeResult));
    if (!appMutex || !wakeRequests || !wakeResults) {
        ESP_LOGE(TAG, "Unable to allocate command coordination state");
        return;
    }

    uint8_t mac[6]{};
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac));
    // ESP.getEfuseMac() in the original firmware formats these bytes in little-endian order. 
    // Keep the board ID and default topic stable.
    char id[13];
    std::snprintf(id, sizeof(id), "%02x%02x%02x%02x%02x%02x", mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
    deviceId = id;
    settings.topicPrefix = "wake-remote-pc/" + deviceId;

    std::string storageError;
    storageReady = initConfigStore(storageError);
    if (storageReady) {
        std::string loadError;
        loadConfig(settings, loadError);
        if (!loadError.empty()) ESP_LOGW(TAG, "%s", loadError.c_str());
    } else {
        ESP_LOGE(TAG, "Storage unavailable: %s", storageError.c_str());
    }

    configureResetButton();
    ESP_LOGI(TAG, "Wake Remote PC 2.0.0 | device %s | ESP-IDF %s", id, esp_get_idf_version());
    if (!beginNetwork(settings, deviceId.c_str())) {
        ESP_LOGE(TAG, "Network initialization failed; see preceding errors");
    }
    // Network initialization starts the radio before drawing session entropy.
    csrfToken = makeRandomHex(16);
    if (!beginUsbKeyboard(deviceId.c_str())) {
        ESP_LOGE(TAG, "USB keyboard initialization failed; portal remains available for diagnostics");
    }
    if (!beginMqttService(settings, deviceId.c_str(), wakeRequests, wakeResults)) {
        ESP_LOGE(TAG, "MQTT service initialization failed");
    }
    if (!beginWebServer()) ESP_LOGE(TAG, "HTTP server initialization failed");
    ESP_LOGI(TAG, "Setup: ESP32_Config, http://192.168.4.1 (no device-key login)");
    coordinator();
}
