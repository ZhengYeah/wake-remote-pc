#include "captive_dns.h"

#include <cstring>

namespace wakepc {
namespace {
uint16_t read16(const uint8_t* data) {
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}
}

// Build a minimal DNS response for a query to the captive portal's IP address.
size_t captiveDnsAnswer(uint8_t* packet, size_t length, size_t capacity) {
    if (!packet || length > capacity || length < 12 || (packet[2] & 0xf8) ||
        read16(packet + 4) != 1 || read16(packet + 6) != 0 || read16(packet + 8) != 0) return 0;
    size_t offset = 12;
    size_t nameBytes = 0;
    while (offset < length && packet[offset]) {
        const uint8_t labelLength = packet[offset++];
        if (labelLength > 63 || offset + labelLength >= length ||
            nameBytes + labelLength + 1 > 254) return 0;
        nameBytes += labelLength + 1;
        offset += labelLength;
    }
    if (offset >= length || offset + 5 > length) return 0;
    ++offset;
    const uint16_t type = read16(packet + offset);
    if (read16(packet + offset + 2) != 1) return 0;
    offset += 4;
    packet[2] = static_cast<uint8_t>(0x84 | (packet[2] & 1));
    packet[3] = 0;
    packet[6] = packet[7] = packet[8] = packet[9] = packet[10] = packet[11] = 0;
    if (type != 1) return offset;
    if (offset + 16 > capacity) return 0;
    const uint8_t answer[] = {0xc0, 0x0c, 0x00, 0x01, 0x00, 0x01,
                              0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 192, 168, 4, 1};
    std::memcpy(packet + offset, answer, sizeof(answer));
    packet[7] = 1;
    return offset + sizeof(answer);
}

}  // namespace wakepc
