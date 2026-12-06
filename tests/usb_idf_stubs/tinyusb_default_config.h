#pragma once
#include "tinyusb.h"
inline tinyusb_config_t stubDefaultConfig(void (*cb)(tinyusb_event_t*, void*)) {
    tinyusb_config_t config{};
    config.event_cb = cb;
    return config;
}
#define TINYUSB_DEFAULT_CONFIG(cb) stubDefaultConfig(cb)
