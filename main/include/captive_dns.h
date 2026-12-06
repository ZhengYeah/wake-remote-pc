#pragma once

#include <cstddef>
#include <cstdint>

namespace wakepc {

// In-place reply to a single DNS IN question. A maps to the setup AP address;
// other query types receive NODATA. Malformed/unsupported packets return zero.
// The caller must receive only from the AP interface and bound the buffer.
size_t captiveDnsAnswer(uint8_t* packet, size_t length, size_t capacity);

}  // namespace wakepc
