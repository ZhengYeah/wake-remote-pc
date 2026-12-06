#pragma once

#include <cstdint>
#include "esp_timer.h"

namespace wakepc {
inline uint32_t millisNow() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}
inline uint64_t uptimeSeconds() {
    return static_cast<uint64_t>(esp_timer_get_time() / 1000000);
}
}
