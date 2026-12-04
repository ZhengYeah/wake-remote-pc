#pragma once

#include <Arduino.h>
#include "wake_core.h"

namespace wakepc {
struct WakeResult {
  bool ok;
  char code[40];
  char message[192];
};

bool beginUsbKeyboard(const char* serialNumber);
bool usbMounted();
bool usbSuspended();
bool usbRemoteWakeEnabled();
// Main-loop use only; a request never blocks waiting for the PC to resume.
bool startUsbWake(const Config& config, uint32_t now, WakeResult& immediateError);
void pollUsbWake(uint32_t now);
bool takeUsbWakeResult(WakeResult& output);
bool usbWakeBusy();
// While a key may be held, the main loop must prioritize polling over blocking
// HTTP/Wi-Fi operations. A background release obligation alone returns false.
bool usbKeyTransitionActive();
}  // namespace wakepc

