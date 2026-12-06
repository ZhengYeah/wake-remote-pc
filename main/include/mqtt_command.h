#pragma once

#include <cstddef>
#include <cstdint>

namespace wakepc {

enum class CommandParseResult { Ignore, Partial, Rejected, Ready };

// Bounded MQTT event assembler, independent of the SDK for host verification.
// A rejected command produces one rejection even if many fragments follow it.
class MqttCommandAssembler {
public:
    CommandParseResult consume(bool topicMatches, bool retained, bool subscribed,
                               const uint8_t* data, int dataLength,
                               int totalLength, int offset, uint32_t now);
    uint32_t receivedAt() const { return receivedAt_; }
    void reset();

private:
    bool active_ = false;
    bool rejected_ = false;
    size_t received_ = 0;
    uint32_t receivedAt_ = 0;
    uint8_t payload_[4]{};
};

}  // namespace wakepc
