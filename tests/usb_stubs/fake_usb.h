#pragma once

#include "Arduino.h"
#include <string>
#include <vector>

namespace fake_usb {

struct Report {
    uint8_t id;
    std::vector<uint8_t> bytes;
    uint32_t timeoutMs;
};

extern esp_event_handler_t eventHandler;
extern bool endpointReady;
extern bool sendSucceeds;
extern bool remoteWakeSucceeds;
extern unsigned int remoteWakeCalls;
extern bool began;
extern bool descriptorBegan;
extern bool attributesSetBeforeBegin;
extern uint8_t attributes;
extern uint16_t powerMa;
extern std::string serialNumber;
extern std::vector<Report> reports;

void event(int32_t id, bool remoteWakeEnabled = false);
bool send(uint8_t reportId, const void* data, size_t length, uint32_t timeoutMs);

}  // namespace fake_usb
