#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "wake_core.h"

namespace wakepc {

bool beginMqttService(const Config& config, const char* deviceId,
                      QueueHandle_t requests, QueueHandle_t results);
bool mqttConnected();
const char* mqttStateText();
int mqttLastError();
// Asynchronous: safe for HTTP and other tasks; the MQTT worker publishes its
// offline status and closes the connection without blocking the caller.
void requestMqttShutdown();

}  // namespace wakepc
