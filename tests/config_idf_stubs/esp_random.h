#pragma once
#include <cstddef>
#include <cstring>
inline void esp_fill_random(void* destination, size_t size) { std::memset(destination, 0x5a, size); }
