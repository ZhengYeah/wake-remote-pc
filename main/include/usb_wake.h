#pragma once

#include <cstdint>
#include "wake_core.h"

namespace wakepc {

// Reads of the counters/event state are atomic. 
// The raw stack values and the event values may briefly differ while TinyUSB is processing a transition.
struct UsbDiagnostics {
    bool initialized;
    bool mounted;
    bool suspended;
    bool remoteWakeEnabled;
    bool hidReady;
    bool eventMounted;
    bool eventSuspended;
    bool releasePending;
    bool busy;
    uint32_t mountCount;
    uint32_t unmountCount;
    uint32_t suspendCount;
    uint32_t resumeCount;
    uint32_t reportCompleteCount;
    uint32_t reportFailureCount;
    uint32_t lastEventMs;
    const char* lastEvent;
};

bool beginUsbKeyboard(const char* serialNumber);
// Coordinator-only, terminal shutdown for reboot. 
// Refuses future wake requests and reinitialization. 
// On success USB's pull-up has been disconnected; stop polling and wait at least 100 ms before esp_restart so the host sees removal.
// This is not a general-purpose driver uninstall/reinitialize operation.
bool disconnectUsbForRestart();
bool usbMounted();
bool usbSuspended();
bool usbRemoteWakeEnabled();
UsbDiagnostics usbDiagnostics();

// These three functions have one owner: the application coordinator task.
// Use uint32_t(esp_timer_get_time() / 1000) for now. No function waits for USB.
bool startUsbWake(const Config& config, uint32_t now, WakeResult& immediateError);
void pollUsbWake(uint32_t now);
bool takeUsbWakeResult(WakeResult& output);

// Safe to read from the HTTP/MQTT tasks. A pending release also counts as busy.
bool usbWakeBusy();
bool usbKeyTransitionActive();

}  // namespace wakepc
