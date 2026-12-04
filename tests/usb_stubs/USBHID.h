#pragma once

#include "fake_usb.h"

enum { HID_REPORT_ID_KEYBOARD = 1 };

class USBHID {
public:
    bool ready() { return fake_usb::endpointReady; }
    bool SendReport(uint8_t reportId, const void* data, size_t length, uint32_t timeoutMs = 100) {
        return fake_usb::send(reportId, data, length, timeoutMs);
    }
};
