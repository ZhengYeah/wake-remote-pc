#pragma once
#include <cstdint>

// Host-side contract doubles only. The real ESP-IDF build validates TinyUSB
// headers/descriptors; these tests exercise scheduling and failure recovery.
constexpr uint8_t TUSB_DESC_CONFIG_ATT_SELF_POWERED = 0x40;
constexpr uint8_t TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP = 0x20;
constexpr uint8_t TUSB_DESC_DEVICE = 1;
constexpr uint8_t HID_ITF_PROTOCOL_KEYBOARD = 1;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTCTRL = 0x01;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTSHIFT = 0x02;
constexpr uint8_t KEYBOARD_MODIFIER_LEFTALT = 0x04;
constexpr uint8_t HID_KEY_ENTER = 0x28;
constexpr uint8_t HID_KEY_SPACE = 0x2c;
constexpr uint8_t HID_KEY_F13 = 0x68;
#define CFG_TUD_ENDPOINT0_SIZE 64
#define TUD_CONFIG_DESC_LEN 9
#define TUD_HID_DESC_LEN 25
#define TUD_HID_REPORT_DESC_KEYBOARD() 0x05, 0x01, 0x09, 0x06
#define TUD_CONFIG_DESCRIPTOR(n, ifs, str, len, attr, ma) \
    9, 2, uint8_t(len), uint8_t((len)>>8), ifs, n, str, uint8_t(0x80|(attr)), uint8_t((ma)/2)
#define TUD_HID_DESCRIPTOR(itf, str, protocol, rlen, ep, size, interval) \
    9, 4, itf, 0, 1, 3, 1, protocol, str, \
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, uint8_t(rlen), uint8_t((rlen)>>8), \
    7, 5, ep, 3, uint8_t(size), uint8_t((size)>>8), interval

struct hid_keyboard_report_t { uint8_t modifier, reserved, keycode[6]; };
struct tusb_desc_device_t {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
enum hid_report_type_t { HID_REPORT_TYPE_INVALID, HID_REPORT_TYPE_INPUT,
                         HID_REPORT_TYPE_OUTPUT, HID_REPORT_TYPE_FEATURE };
bool tud_mounted();
bool tud_suspended();
bool tud_hid_ready();
bool tud_disconnect();
bool tud_hid_keyboard_report(uint8_t reportId, uint8_t modifier, const uint8_t keycode[6]);
extern "C" {
const uint8_t* tud_hid_descriptor_report_cb(uint8_t instance);
uint16_t tud_hid_get_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t*, uint16_t);
void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, const uint8_t*, uint16_t);
void tud_hid_report_complete_cb(uint8_t, const uint8_t*, uint16_t);
void tud_hid_report_failed_cb(uint8_t, hid_report_type_t, const uint8_t*, uint16_t);
}
