#pragma once
#include "tusb.h"
using esp_err_t = int;
constexpr int ESP_OK = 0, ESP_FAIL = -1;
inline const char* esp_err_to_name(int) { return "stub_error"; }
enum tinyusb_port_t { TINYUSB_PORT_FULL_SPEED_0 };
enum tinyusb_event_id_t { TINYUSB_EVENT_ATTACHED, TINYUSB_EVENT_DETACHED,
                          TINYUSB_EVENT_SUSPENDED, TINYUSB_EVENT_RESUMED };
struct tinyusb_event_t {
    tinyusb_event_id_t id;
    uint8_t rhport = 0;
    struct { bool remote_wakeup = false; } suspended;
};
struct tinyusb_config_t {
    tinyusb_port_t port = TINYUSB_PORT_FULL_SPEED_0;
    struct { bool skip_setup = false, self_powered = false; int vbus_monitor_io = -1; } phy;
    struct {
        const tusb_desc_device_t* device = nullptr;
        const char** string = nullptr;
        int string_count = 0;
        const uint8_t* full_speed_config = nullptr;
    } descriptor;
    void (*event_cb)(tinyusb_event_t*, void*) = nullptr;
    void* event_arg = nullptr;
};
esp_err_t tinyusb_driver_install(const tinyusb_config_t*);
esp_err_t tinyusb_remote_wakeup();
