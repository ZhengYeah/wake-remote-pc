#pragma once
namespace wakepc {
bool mqttConnected();
const char* mqttStateText();
int mqttLastError();
}
