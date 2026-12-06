#pragma once

namespace wakepc {
// HTTP runs in its own ESP-IDF server task; it never sends HID reports directly.
bool beginWebServer();
}  // namespace wakepc
