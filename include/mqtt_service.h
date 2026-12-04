#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include "usb_wake.h"
#include "wake_core.h"

namespace wakepc {
struct WakeRequest { uint32_t receivedAt; };
bool beginMqttService(const Config& config, const char* deviceId,
                      QueueHandle_t requests, QueueHandle_t results);
bool mqttConnected();
const char* mqttStateText();
int mqttLastError();
void requestMqttShutdown();
}  // namespace wakepc

