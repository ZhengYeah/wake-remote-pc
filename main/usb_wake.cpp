#include "usb_wake.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tusb.h"
#include "settings.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(CONFIG_IDF_TARGET_ESP32S2)
#error "Wake Remote PC requires an ESP32-S3 or ESP32-S2 native USB OTG port."
#endif
#if !CONFIG_TINYUSB_SUSPEND_CALLBACK || !CONFIG_TINYUSB_RESUME_CALLBACK
#error "Enable the esp_tinyusb suspend and resume callbacks in sdkconfig."
#endif
#if CONFIG_TINYUSB_HID_COUNT != 1
#error "The wake device requires exactly one TinyUSB HID interface."
#endif

namespace {
constexpr char TAG[] = "usb_wake";
constexpr uint32_t kRetryMs = 50;
constexpr uint32_t kResumeSettleMs = 250;
// USB remote wake requires at least 5 ms idle. 
// Waiting another 5 ms from the suspend callback is deliberately conservative (the callback follows bus idle).
constexpr uint32_t kMinimumSuspendMs = 5;

enum class Stage { Idle, WaitWake, WaitResume, Settle, Press, WaitPress, Hold, Release };
enum class Transfer { None, Press, Release };
enum class UsbEvent { None, Mounted, Unmounted, Suspended, Resumed, Shutdown };

std::atomic<bool> initialized{false};
std::atomic<bool> shuttingDown{false};
std::atomic<bool> eventMounted{false};
std::atomic<bool> eventSuspended{false};
std::atomic<bool> hostArmed{false};
std::atomic<bool> releasePending{false};
std::atomic<Stage> stage{Stage::Idle};
std::atomic<Transfer> inFlight{Transfer::None};
std::atomic<UsbEvent> lastEvent{UsbEvent::None};
std::atomic<uint32_t> lastEventMs{0}, suspendedAtMs{0};
std::atomic<uint32_t> mounts{0}, unmounts{0}, suspends{0}, resumes{0};
std::atomic<uint32_t> completeCount{0}, failureCount{0};
std::atomic<uint32_t> pressCompletions{0}, releaseCompletions{0};
std::atomic<uint32_t> connectionEpoch{0}, transferEpoch{0};
std::atomic<uint8_t> currentModifier{0}, currentKey{0}, keyboardLeds{0};
std::atomic<uint8_t> expectedModifier{0}, expectedKey{0};

// Only the coordinator task accesses these variables.
uint32_t stageSince = 0, lastAttempt = 0, pressEpoch = 0;
uint32_t pressBaseline = 0, failureBaseline = 0, releaseBaseline = 0;
bool releaseAwaiting = false, readyResult = false;
bool pressConfirmed = false, remoteWakeRequested = false;
uint16_t holdMs = 100;
hid_keyboard_report_t keyReport{};
wakepc::WakeResult result{};
char serialString[64]{};

// No report ID: the eight-byte input report also works in HID boot protocol.
const uint8_t reportDescriptor[] = {TUD_HID_REPORT_DESC_KEYBOARD()};
static_assert(sizeof(hid_keyboard_report_t) == 8, "Boot keyboard reports must be eight bytes");

#ifdef CONFIG_WAKE_USB_SELF_POWERED
constexpr uint8_t kPowerAttributes = TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP |
                                     TUSB_DESC_CONFIG_ATT_SELF_POWERED;
#else
constexpr uint8_t kPowerAttributes = TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP;
#endif

const uint8_t configurationDescriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN,
                          kPowerAttributes, (CONFIG_WAKE_USB_MAX_POWER_MA + 1) & ~1),
    TUD_HID_DESCRIPTOR(0, 4, HID_ITF_PROTOCOL_KEYBOARD, sizeof(reportDescriptor),
                       0x81, sizeof(hid_keyboard_report_t), 10),
};

// Espressif/TinyUSB development VID/PID. Obtain an allocated VID/PID for a commercial product. 
// A class-at-interface device avoids composite CDC quirks.
const tusb_desc_device_t deviceDescriptor = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0,
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 0,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303a,
    .idProduct = 0x4004,
    .bcdDevice = 0x0200,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

const char* stringDescriptors[] = {
    "\x09\x04", "Wake Remote PC", "Wake Remote PC Keyboard (ESP-IDF)",
    serialString, "Wake Keyboard",
};

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

const char* eventName(UsbEvent event) {
    switch (event) {
        case UsbEvent::Mounted: return "mounted";
        case UsbEvent::Unmounted: return "unmounted";
        case UsbEvent::Suspended: return "suspended";
        case UsbEvent::Resumed: return "resumed";
        case UsbEvent::Shutdown: return "shutdown";
        default: return "none";
    }
}

void deviceEvent(tinyusb_event_t* event, void*) {
    if (!event || shuttingDown.load()) return;
    const uint32_t now = nowMs();
    switch (event->id) {
        case TINYUSB_EVENT_ATTACHED:
            eventMounted.store(true);
            eventSuspended.store(false);
            hostArmed.store(false);
            mounts.fetch_add(1);
            connectionEpoch.fetch_add(1);
            inFlight.store(Transfer::None);
            currentModifier.store(0);
            currentKey.store(0);
            lastEvent.store(UsbEvent::Mounted);
            break;
        case TINYUSB_EVENT_DETACHED:
            eventMounted.store(false);
            eventSuspended.store(false);
            hostArmed.store(false);
            unmounts.fetch_add(1);
            connectionEpoch.fetch_add(1);
            inFlight.store(Transfer::None);
            currentModifier.store(0);
            currentKey.store(0);
            lastEvent.store(UsbEvent::Unmounted);
            // A release obligation survives disconnect/re-enumeration. 
            // Nothing here sends a report or starts another remote-wakeup request.
            break;
        case TINYUSB_EVENT_SUSPENDED:
            eventSuspended.store(true);
            hostArmed.store(event->suspended.remote_wakeup);
            suspendedAtMs.store(now);
            suspends.fetch_add(1);
            lastEvent.store(UsbEvent::Suspended);
            break;
        case TINYUSB_EVENT_RESUMED:
            eventSuspended.store(false);
            hostArmed.store(false);
            resumes.fetch_add(1);
            lastEvent.store(UsbEvent::Resumed);
            break;
        default: return;
    }
    lastEventMs.store(now);
    ESP_LOGI(TAG, "%s: mounted=%d suspended=%d host_wake=%d",
             eventName(lastEvent.load()), tud_mounted(), tud_suspended(), hostArmed.load());
}

void finish(bool ok, const char* code, const char* message) {
    wakepc::setWakeResult(result, ok, code, message);
    readyResult = true;
    stage.store(Stage::Idle);
}

bool endpointReady() {
    return !shuttingDown.load() && initialized.load() &&
           tud_mounted() && !tud_suspended() && tud_hid_ready();
}

bool minimumSuspendElapsed() {
    // The USB callback can be newer than pollUsbWake's caller-supplied clock.
    // Read its timestamp before sampling time, so unsigned wraparound arithmetic
    // cannot mistake a future callback timestamp for a very old suspension.
    const uint32_t since = suspendedAtMs.load();
    return wakepc::elapsed(nowMs(), since, kMinimumSuspendMs);
}

bool queueReport(Transfer kind, const hid_keyboard_report_t& report) {
    if (!endpointReady()) return false;
    Transfer expected = Transfer::None;
    if (!inFlight.compare_exchange_strong(expected, kind)) return false;
    transferEpoch.store(connectionEpoch.load());
    expectedModifier.store(report.modifier);
    expectedKey.store(report.keycode[0]);
    // Set the expected transfer before calling TinyUSB: the completion callback
    // may run on the USB task before this function returns.
    const bool accepted = tud_hid_keyboard_report(0, report.modifier, report.keycode);
    if (!accepted) {
        expected = kind;
        inFlight.compare_exchange_strong(expected, Transfer::None);
    }
    return accepted;
}

// Safe to call both during the bounded operation and after a release timeout.
// It never requests remote wake, and never sends another key-down.
bool serviceRelease(uint32_t now) {
    if (releaseAwaiting) {
        if (releaseCompletions.load() != releaseBaseline) {
            releaseAwaiting = false;
            releasePending.store(false);
            return true;
        }
        if (inFlight.load() != Transfer::Release) releaseAwaiting = false;
    }
    if (!releaseAwaiting && endpointReady() &&
        wakepc::elapsed(now, lastAttempt, kRetryMs)) {
        lastAttempt = now;
        releaseBaseline = releaseCompletions.load();
        const hid_keyboard_report_t empty{};
        releaseAwaiting = queueReport(Transfer::Release, empty);
    }
    return false;
}

void beginRelease(uint32_t now) {
    stage.store(Stage::Release);
    stageSince = now;
    lastAttempt = now - kRetryMs;
}
}  // namespace

// These class callbacks are owned by the application. esp_tinyusb owns the
// mount/unmount/suspend/resume callbacks and dispatches deviceEvent above.
extern "C" const uint8_t* tud_hid_descriptor_report_cb(uint8_t instance) {
    return instance == 0 ? reportDescriptor : nullptr;
}

extern "C" uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t reportId,
                                         hid_report_type_t type, uint8_t* buffer,
                                         uint16_t requested) {
    if (instance != 0 || reportId != 0 || !buffer) return 0;
    if (type == HID_REPORT_TYPE_INPUT) {
        hid_keyboard_report_t report{};
        if (!shuttingDown.load()) {
            report.modifier = currentModifier.load();
            report.keycode[0] = currentKey.load();
        }
        const auto length = std::min<uint16_t>(requested, sizeof(report));
        std::memcpy(buffer, &report, length);
        return length;
    }
    if (type == HID_REPORT_TYPE_OUTPUT && requested > 0) {
        buffer[0] = keyboardLeds.load();
        return 1;
    }
    return 0;
}

extern "C" void tud_hid_set_report_cb(uint8_t instance, uint8_t reportId,
                                      hid_report_type_t type, const uint8_t* buffer,
                                      uint16_t size) {
    if (instance == 0 && reportId == 0 && type == HID_REPORT_TYPE_OUTPUT && buffer && size) {
        keyboardLeds.store(buffer[0]);
    }
}

extern "C" void tud_hid_report_complete_cb(uint8_t instance, const uint8_t* bytes,
                                           uint16_t length) {
    if (shuttingDown.load() || instance != 0 || !bytes || length != sizeof(hid_keyboard_report_t)) return;
    completeCount.fetch_add(1);
    const Transfer kind = inFlight.load();
    if (kind == Transfer::None || transferEpoch.load() != connectionEpoch.load()) return;
    const bool empty = std::all_of(bytes, bytes + length, [](uint8_t byte) { return byte == 0; });
    const bool isExpectedPress = !empty && bytes[0] == expectedModifier.load() &&
                                bytes[1] == 0 && bytes[2] == expectedKey.load() &&
                                std::all_of(bytes + 3, bytes + length, [](uint8_t b) { return b == 0; });
    if ((kind == Transfer::Release && !empty) || (kind == Transfer::Press && !isExpectedPress)) {
        // In particular, a late key-down completion cannot acknowledge key-up.
        return;
    }
    currentModifier.store(bytes[0]);
    currentKey.store(bytes[2]);
    if (kind == Transfer::Release) releaseCompletions.fetch_add(1);
    else pressCompletions.fetch_add(1);
    // Keep ownership until all callback reads of TinyUSB's shared buffer finish.
    inFlight.store(Transfer::None);
}

extern "C" void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t type,
                                         const uint8_t*, uint16_t) {
    if (!shuttingDown.load() && instance == 0 && type == HID_REPORT_TYPE_INPUT) {
        failureCount.fetch_add(1);
        inFlight.store(Transfer::None);
    }
}

namespace wakepc {
bool beginUsbKeyboard(const char* serialNumber) {
    if (initialized.load() || shuttingDown.load()) return false;
    std::snprintf(serialString, sizeof(serialString), "%s", serialNumber ? serialNumber : "wakepc");
    tinyusb_config_t config = TINYUSB_DEFAULT_CONFIG(deviceEvent);
    config.port = TINYUSB_PORT_FULL_SPEED_0;
    config.descriptor.device = &deviceDescriptor;
    config.descriptor.full_speed_config = configurationDescriptor;
    config.descriptor.string = stringDescriptors;
    config.descriptor.string_count = sizeof(stringDescriptors) / sizeof(stringDescriptors[0]);
#ifdef CONFIG_WAKE_USB_SELF_POWERED
    if (!GPIO_IS_VALID_GPIO(CONFIG_WAKE_USB_VBUS_GPIO) ||
        CONFIG_WAKE_USB_VBUS_GPIO == 19 || CONFIG_WAKE_USB_VBUS_GPIO == 20 ||
        CONFIG_WAKE_USB_VBUS_GPIO == CONFIG_WAKE_RESET_GPIO) {
        ESP_LOGE(TAG, "VBUS sense GPIO is invalid or conflicts with native USB/factory reset");
        return false;
    }
    config.phy.self_powered = true;
    config.phy.vbus_monitor_io = CONFIG_WAKE_USB_VBUS_GPIO;
#endif
    const esp_err_t error = tinyusb_driver_install(&config);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "USB initialization failed: %s", esp_err_to_name(error));
        return false;
    }
    initialized.store(true);
    return true;
}

bool disconnectUsbForRestart() {
    // Terminal barrier first: even a failed detach cannot accept another press.
    shuttingDown.store(true);
    if (initialized.load() && !tud_disconnect()) return false;
    initialized.store(false);
    // Only retire a release obligation after the driver accepted a physical detach. 
    // The caller supplies the 100 ms removal grace period before reset.
    inFlight.store(Transfer::None);
    releasePending.store(false);
    releaseAwaiting = false;
    readyResult = false;
    stage.store(Stage::Idle);
    currentModifier.store(0);
    currentKey.store(0);
    eventMounted.store(false);
    eventSuspended.store(false);
    hostArmed.store(false);
    lastEvent.store(UsbEvent::Shutdown);
    lastEventMs.store(nowMs());
    return true;
}

bool usbMounted() { return initialized.load() && tud_mounted(); }
bool usbSuspended() { return initialized.load() && tud_suspended(); }
bool usbRemoteWakeEnabled() { return usbSuspended() && hostArmed.load(); }
bool usbWakeBusy() { return stage.load() != Stage::Idle || releasePending.load(); }
bool usbKeyTransitionActive() {
    const Stage current = stage.load();
    return current == Stage::WaitPress || current == Stage::Hold || current == Stage::Release;
}

UsbDiagnostics usbDiagnostics() {
    return {initialized.load(), usbMounted(), usbSuspended(), usbRemoteWakeEnabled(),
            endpointReady(), eventMounted.load(), eventSuspended.load(), releasePending.load(),
            usbWakeBusy(), mounts.load(), unmounts.load(), suspends.load(), resumes.load(),
            completeCount.load(), failureCount.load(), lastEventMs.load(), eventName(lastEvent.load())};
}

bool startUsbWake(const Config& config, uint32_t now, WakeResult& error) {
    if (shuttingDown.load()) {
        setWakeResult(error, false, "restarting", "The USB keyboard is disconnecting for restart.");
        return false;
    }
    if (usbWakeBusy() || readyResult) {
        setWakeResult(error, false, "usb_busy", "A key sequence or pending key release is still active.");
        return false;
    }
    if (!usbMounted()) {
        setWakeResult(error, false, "usb_not_mounted",
                      "The USB keyboard is not enumerated. Check the native USB connection and USB diagnostics.");
        return false;
    }
    if (usbSuspended() && !usbRemoteWakeEnabled()) {
        setWakeResult(error, false, "wake_not_armed", "Windows has not enabled remote wake for this USB keyboard.");
        return false;
    }
    keyReport = {};
    if (config.wakeKey == "SHIFT") keyReport.modifier = KEYBOARD_MODIFIER_LEFTSHIFT;
    else if (config.wakeKey == "CTRL") keyReport.modifier = KEYBOARD_MODIFIER_LEFTCTRL;
    else if (config.wakeKey == "ALT") keyReport.modifier = KEYBOARD_MODIFIER_LEFTALT;
    else if (config.wakeKey == "SPACE") keyReport.keycode[0] = HID_KEY_SPACE;
    else if (config.wakeKey == "ENTER") keyReport.keycode[0] = HID_KEY_ENTER;
    else if (config.wakeKey == "F13") keyReport.keycode[0] = HID_KEY_F13;
    else {
        setWakeResult(error, false, "invalid_key", "The configured key is unsupported.");
        return false;
    }
    holdMs = config.keyHoldMs;
    pressConfirmed = false;
    remoteWakeRequested = usbSuspended();
    releaseAwaiting = false;
    stageSince = now;
    stage.store(remoteWakeRequested ? Stage::WaitWake : Stage::Press);
    return true;
}

void pollUsbWake(uint32_t now) {
    if (shuttingDown.load()) return;
    switch (stage.load()) {
        case Stage::Idle:
            if (releasePending.load()) serviceRelease(now);
            return;
        case Stage::WaitWake:
            if (!usbMounted()) {
                finish(false, "usb_not_mounted", "USB disconnected before a remote-wake signal could be sent.");
            } else if (!usbSuspended()) {
                stage.store(Stage::Settle);
                stageSince = now;
            } else if (!usbRemoteWakeEnabled()) {
                finish(false, "wake_not_armed", "The USB host has not armed this keyboard for remote wake.");
            } else if (minimumSuspendElapsed()) {
                if (tinyusb_remote_wakeup() != ESP_OK) {
                    finish(false, "remote_wake_failed", "The USB stack rejected the remote-wake request.");
                } else {
                    hostArmed.store(false);  // esp_tinyusb permits one request per suspend.
                    stage.store(Stage::WaitResume);
                    stageSince = nowMs();
                }
            }
            return;
        case Stage::WaitResume:
            if (endpointReady()) {
                stage.store(Stage::Settle);
                stageSince = now;
            } else if (elapsed(now, stageSince, USB_RESUME_TIMEOUT_MS)) {
                finish(false, "resume_timeout", "Remote wake was requested, but USB did not resume within 30 seconds.");
            }
            return;
        case Stage::Settle:
            if (elapsed(now, stageSince, kResumeSettleMs)) {
                stage.store(Stage::Press);
                stageSince = now;
            }
            return;
        case Stage::Press:
            if (endpointReady()) {
                pressBaseline = pressCompletions.load();
                failureBaseline = failureCount.load();
                pressEpoch = connectionEpoch.load();
                if (queueReport(Transfer::Press, keyReport)) {
                    releasePending.store(true);
                    stage.store(Stage::WaitPress);
                    stageSince = now;
                    return;
                }
            }
            if (elapsed(now, stageSince, USB_REPORT_TIMEOUT_MS)) {
                finish(false, "keyboard_not_ready", "The USB keyboard endpoint did not become ready; no key was sent.");
            }
            return;
        case Stage::WaitPress:
            if (connectionEpoch.load() != pressEpoch || failureCount.load() != failureBaseline) {
                beginRelease(now);
            } else if (pressCompletions.load() != pressBaseline) {
                pressConfirmed = true;
                stage.store(Stage::Hold);
                stageSince = now;
            } else if (elapsed(now, stageSince, USB_REPORT_TIMEOUT_MS)) {
                beginRelease(now);
            }
            return;
        case Stage::Hold:
            if (!usbMounted() || usbSuspended() || elapsed(now, stageSince, holdMs)) beginRelease(now);
            return;
        case Stage::Release:
            if (serviceRelease(now)) {
                if (!pressConfirmed) {
                    finish(false, "key_transfer_failed", "Key-down was not confirmed; an all-keys-up report was delivered.");
                } else {
                    finish(true, "key_sent", remoteWakeRequested
                        ? "USB resumed. Key-down and key-up transfers completed. "
                          "Wait 30 seconds from the wake command before checking whether the PC is awake."
                        : "Key-down and key-up transfers completed. "
                          "Wait 30 seconds from the wake command before checking whether the PC is awake.");
                }
            } else if (elapsed(now, stageSince, USB_REPORT_TIMEOUT_MS)) {
                finish(false, "release_pending", "Key release is pending until USB is ready. Further key presses are blocked.");
            }
            return;
    }
}

bool takeUsbWakeResult(WakeResult& output) {
    if (!readyResult) return false;
    output = result;
    readyResult = false;
    return true;
}
}  // namespace wakepc
