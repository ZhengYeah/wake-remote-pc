#pragma once

#include <cstdint>

// Compile-time defaults. Credentials are provisioned through the web portal.
constexpr char CONFIG_AP_SSID[] = "ESP32_Config";
constexpr char ADMIN_USER[] = "admin";
constexpr char NVS_NAMESPACE[] = "wakepc";
constexpr uint8_t RESET_BUTTON_PIN = 0;  // BOOT on ESP32-S3-DevKitC-1
constexpr uint32_t RESET_HOLD_MS = 10000;
constexpr uint32_t WAKE_COOLDOWN_MS = 5000;
constexpr uint32_t USB_RESUME_TIMEOUT_MS = 10000;
constexpr uint32_t USB_REPORT_TIMEOUT_MS = 2000;
constexpr size_t MAX_CONFIG_BODY_BYTES = 10000;

