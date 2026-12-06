#include "mqtt_command.h"

#include <cstring>

namespace wakepc {

void MqttCommandAssembler::reset() {
    active_ = false;
    rejected_ = false;
    received_ = 0;
    receivedAt_ = 0;
    std::memset(payload_, 0, sizeof(payload_));
}

CommandParseResult MqttCommandAssembler::consume(bool topicMatches, bool retained, bool subscribed,
                                                const uint8_t* data, int dataLength,
                                                int totalLength, int offset, uint32_t now) {
    if (offset == 0) {
        reset();
        if (!topicMatches) return CommandParseResult::Ignore;
        active_ = true;
        receivedAt_ = now;
        if (retained || totalLength != 4 || !subscribed) {
            rejected_ = true;
            return CommandParseResult::Rejected;
        }
    }
    if (!active_ || rejected_) return CommandParseResult::Ignore;
    if (retained || offset < 0 || dataLength < 0 || totalLength != 4 ||
        static_cast<size_t>(offset) != received_ ||
        static_cast<size_t>(dataLength) > sizeof(payload_) - received_ ||
        (dataLength && !data)) {
        rejected_ = true;
        return CommandParseResult::Rejected;
    }
    if (dataLength) {
        std::memcpy(payload_ + received_, data, static_cast<size_t>(dataLength));
        received_ += static_cast<size_t>(dataLength);
    }
    if (received_ != sizeof(payload_)) return CommandParseResult::Partial;
    active_ = false;
    return std::memcmp(payload_, "wake", 4) == 0 ? CommandParseResult::Ready : CommandParseResult::Rejected;
}

}  // namespace wakepc
