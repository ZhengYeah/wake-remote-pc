#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

// Only the Arduino declarations consumed by usb_wake.cpp are modeled here.
// These stubs are not a replacement for compiling against the ESP32 framework.
using esp_event_base_t = const char*;
using esp_event_handler_t = void (*)(void*, esp_event_base_t, int32_t, void*);
