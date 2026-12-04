#include "USB.h"

const char* ARDUINO_USB_EVENTS = "ARDUINO_USB_EVENTS";
ESPUSB USB;

namespace fake_usb {

esp_event_handler_t eventHandler = nullptr;
bool endpointReady = true;
bool sendSucceeds = true;
bool remoteWakeSucceeds = true;
unsigned int remoteWakeCalls = 0;
bool began = false;
bool descriptorBegan = false;
bool attributesSetBeforeBegin = false;
uint8_t attributes = 0;
uint16_t powerMa = 0;
std::string serialNumber;
std::vector<Report> reports;

void event(int32_t id, bool remoteWakeEnabled) {
    arduino_usb_event_data_t data{};
    data.suspend.remote_wakeup_en = remoteWakeEnabled;
    if (eventHandler) eventHandler(nullptr, ARDUINO_USB_EVENTS, id, &data);
}

bool send(uint8_t reportId, const void* data, size_t length, uint32_t timeoutMs) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    reports.push_back(Report{reportId, std::vector<uint8_t>(bytes, bytes + length), timeoutMs});
    return sendSucceeds;
}

}  // namespace fake_usb
