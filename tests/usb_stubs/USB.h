#pragma once

#include "fake_usb.h"

extern const char* ARDUINO_USB_EVENTS;

enum arduino_usb_event_t {
    ARDUINO_USB_STARTED_EVENT = 0,
    ARDUINO_USB_STOPPED_EVENT,
    ARDUINO_USB_SUSPEND_EVENT,
    ARDUINO_USB_RESUME_EVENT
};

union arduino_usb_event_data_t {
    struct { bool remote_wakeup_en; } suspend;
};

class ESPUSB {
public:
    void onEvent(esp_event_handler_t callback) { fake_usb::eventHandler = callback; }
    bool productName(const char*) { return !fake_usb::began; }
    bool manufacturerName(const char*) { return !fake_usb::began; }
    bool serialNumber(const char* value) {
        fake_usb::serialNumber = value;
        return !fake_usb::began;
    }
    bool usbAttributes(uint8_t value) {
        fake_usb::attributesSetBeforeBegin = !fake_usb::began;
        fake_usb::attributes = value;
        return !fake_usb::began;
    }
    bool usbPower(uint16_t value) {
        fake_usb::powerMa = value;
        return !fake_usb::began;
    }
    bool begin() {
        fake_usb::began = true;
        return true;
    }
};

extern ESPUSB USB;
