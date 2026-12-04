#pragma once

#include "fake_usb.h"

constexpr uint8_t TUSB_DESC_CONFIG_ATT_SELF_POWERED = 0x40;
constexpr uint8_t TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP = 0x20;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTCTRL = 0x01;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTSHIFT = 0x02;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTALT = 0x04;
constexpr uint8_t HID_KEY_ENTER = 0x28;
constexpr uint8_t HID_KEY_SPACE = 0x2c;
constexpr uint8_t HID_KEY_F13 = 0x68;

struct hid_keyboard_report_t {
    uint8_t modifier;
    uint8_t reserved;
    uint8_t keycode[6];
};

inline bool tud_remote_wakeup() {
    ++fake_usb::remoteWakeCalls;
    return fake_usb::remoteWakeSucceeds;
}
