#include "usb_wake.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(CONFIG_IDF_TARGET_ESP32S2)
#error "This project requires native USB OTG: use an ESP32-S3 or ESP32-S2."
#endif
#if ARDUINO_USB_MODE != 0 || ARDUINO_USB_CDC_ON_BOOT != 0
#error "Use TinyUSB mode and disable USB CDC on boot so remote wake is configured before enumeration."
#endif

#include <USB.h>
#include <USBHID.h>
#include <USBHIDKeyboard.h>
#include <atomic>
#include <cstring>
#include <tusb.h>
#include "settings.h"

namespace wakepc {
namespace {
// USBHIDKeyboard registers the standard keyboard descriptor. SendReport is used
// directly because Keyboard.press() does not report USB transfer failures.
USBHIDKeyboard keyboardDescriptor;
USBHID hid;
std::atomic<bool> mounted{false};
std::atomic<bool> suspended{false};
std::atomic<bool> remoteWakeEnabled{false};
enum class Stage { Idle, WaitResume, Settle, Press, Hold, Release };
Stage stage = Stage::Idle;
uint32_t stageSince = 0;
uint32_t lastAttempt = 0;
bool releasePending = false;
bool failureDuringPress = false;
bool readyResult = false;
bool remoteWakeRequested = false;
uint16_t holdMs = 100;
hid_keyboard_report_t keyReport{};
WakeResult result{};

void usbEvent(void*, esp_event_base_t base, int32_t id, void* eventData) {
  if (base != ARDUINO_USB_EVENTS) return;
  switch (id) {
    case ARDUINO_USB_STARTED_EVENT:
      mounted.store(true);
      suspended.store(false);
      remoteWakeEnabled.store(false);
      break;
    case ARDUINO_USB_STOPPED_EVENT:
      mounted.store(false);
      suspended.store(false);
      remoteWakeEnabled.store(false);
      break;
    case ARDUINO_USB_SUSPEND_EVENT: {
      const auto* data = static_cast<arduino_usb_event_data_t*>(eventData);
      remoteWakeEnabled.store(data && data->suspend.remote_wakeup_en);
      suspended.store(true);
      break;
    }
    case ARDUINO_USB_RESUME_EVENT:
      suspended.store(false);
      remoteWakeEnabled.store(false);
      break;
    default: break;
  }
}

void setResult(WakeResult& target, bool ok, const char* code, const char* message) {
  target.ok = ok;
  snprintf(target.code, sizeof(target.code), "%s", code);
  snprintf(target.message, sizeof(target.message), "%s", message);
}

void finish(bool ok, const char* code, const char* message) {
  setResult(result, ok, code, message);
  readyResult = true;
  stage = Stage::Idle;
}

bool sendReport(const hid_keyboard_report_t& report) {
  return hid.ready() && hid.SendReport(HID_REPORT_ID_KEYBOARD, &report, sizeof(report), 25);
}
}  // namespace

bool beginUsbKeyboard(const char* serialNumber) {
  USB.onEvent(usbEvent);
  USB.productName("Wake Remote PC Keyboard");
  USB.manufacturerName("Wake Remote PC");
  USB.serialNumber(serialNumber);
  // This design uses an independent always-on supply for the Wi-Fi radio.
  // Advertise remote wake BEFORE USB.begin(): descriptors cannot change later.
  USB.usbAttributes(TUSB_DESC_CONFIG_ATT_SELF_POWERED | TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP);
  USB.usbPower(2);
  keyboardDescriptor.begin();
  return USB.begin();
}

bool usbMounted() { return mounted.load(); }
bool usbSuspended() { return suspended.load(); }
bool usbRemoteWakeEnabled() { return remoteWakeEnabled.load(); }
bool usbWakeBusy() { return stage != Stage::Idle || releasePending; }
bool usbKeyTransitionActive() { return stage == Stage::Hold || stage == Stage::Release; }

bool startUsbWake(const Config& config, uint32_t now, WakeResult& error) {
  if (usbWakeBusy()) {
    setResult(error, false, "usb_busy", "A key sequence or pending key release is still active.");
    return false;
  }
  if (usbSuspended() && !usbRemoteWakeEnabled()) {
    setResult(error, false, "wake_not_armed", "Windows has not enabled remote wake for this USB keyboard.");
    return false;
  }
  if (!usbMounted() && !usbSuspended()) {
    setResult(error, false, "usb_not_mounted", "Connect the native USB port to the PC; the keyboard is not enumerated.");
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
    setResult(error, false, "invalid_key", "The configured key is unsupported.");
    return false;
  }
  holdMs = config.keyHoldMs;
  failureDuringPress = false;
  remoteWakeRequested = usbSuspended();
  if (remoteWakeRequested) {
    if (!tud_remote_wakeup()) {
      setResult(error, false, "remote_wake_failed", "The USB remote-wake request was not accepted by the USB stack.");
      return false;
    }
    stage = Stage::WaitResume;
  } else {
    stage = Stage::Press;
  }
  stageSince = now;
  lastAttempt = now - 50;
  return true;
}

void pollUsbWake(uint32_t now) {
  // If a transfer timed out, a key-down might nevertheless have reached the PC.
  // Always keep an all-keys-up report pending until it can be delivered, even
  // across a later suspend/resume or cable reconnect. Never repeat key-down.
  if (stage == Stage::Idle && releasePending) {
    if (!usbSuspended() && usbMounted() && elapsed(now, lastAttempt, 50)) {
      lastAttempt = now;
      const hid_keyboard_report_t empty{};
      if (sendReport(empty)) releasePending = false;
    }
    return;
  }
  switch (stage) {
    case Stage::Idle: return;
    case Stage::WaitResume:
      if (!usbSuspended() && usbMounted() && hid.ready()) {
        stage = Stage::Settle;
        stageSince = now;
      } else if (elapsed(now, stageSince, USB_RESUME_TIMEOUT_MS)) {
        finish(false, "resume_timeout", "Remote wake was requested, but USB did not resume within 10 seconds.");
      }
      return;
    case Stage::Settle:
      if (elapsed(now, stageSince, 250)) {
        stage = Stage::Press;
        stageSince = now;
      }
      return;
    case Stage::Press:
      if (!usbSuspended() && usbMounted() && hid.ready()) {
        releasePending = true;
        const bool sent = sendReport(keyReport);
        stageSince = now;
        failureDuringPress = !sent;
        stage = sent ? Stage::Hold : Stage::Release;
      } else if (elapsed(now, stageSince, USB_REPORT_TIMEOUT_MS)) {
        finish(false, "keyboard_not_ready", "The USB keyboard endpoint did not become ready; no key was sent.");
      }
      return;
    case Stage::Hold:
      if (elapsed(now, stageSince, holdMs)) {
        stage = Stage::Release;
        stageSince = now;
        lastAttempt = now - 50;
      }
      return;
    case Stage::Release: {
      if (elapsed(now, lastAttempt, 50)) {
        lastAttempt = now;
        const hid_keyboard_report_t empty{};
        if (!usbSuspended() && usbMounted() && sendReport(empty)) {
          releasePending = false;
          if (failureDuringPress) {
            finish(false, "key_transfer_failed", "Key-down transfer was not confirmed; an all-keys-up report was delivered.");
          } else {
            finish(true, "key_sent", remoteWakeRequested
                ? "USB resumed; key-down and key-up reports were delivered. PC readiness is not confirmed."
                : "Key-down and key-up reports were delivered. PC readiness is not confirmed.");
          }
          return;
        }
      }
      if (elapsed(now, stageSince, USB_REPORT_TIMEOUT_MS)) {
        finish(false, "release_pending", "Key release is pending until USB is ready. Further key presses are blocked.");
      }
      return;
    }
  }
}

bool takeUsbWakeResult(WakeResult& output) {
  if (!readyResult) return false;
  output = result;
  readyResult = false;
  return true;
}
}  // namespace wakepc
