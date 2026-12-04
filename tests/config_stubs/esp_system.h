#pragma once

#include <cstddef>
#include <cstring>

// Deterministic link stub; native tests do not assess hardware entropy.
inline void esp_fill_random(void* destination, size_t size) {
  std::memset(destination, 0x42, size);
}
