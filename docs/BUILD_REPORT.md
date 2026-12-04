# Build and validation report

Validated on 4 December 2026 for the ESP32-S3 native USB HID implementation.

## Source base

- Repository: https://github.com/ZhengYeah/wake-remote-pc
- Base branch: `main`
- Base revision: `fb4372b8c6791fdfefd59cf0140c39ae5b8eeb6f`
- The base contained `.gitignore` and the MIT license. The firmware, portal,
  documentation, and tests were added locally. No changes were pushed to GitHub.

## Firmware compilation — passed

Command: `pio run -e esp32-s3`

| Item | Result |
| --- | --- |
| Target | ESP32-S3-DevKitC-1-N8, 8 MB flash, no PSRAM required |
| PlatformIO Core used for validation | 6.1.18 |
| Espressif32 platform | 6.12.0 |
| Arduino framework | 2.0.17; package 3.20017.241212+sha.dcc1105b |
| ArduinoMqttClient | 0.1.8 |
| ArduinoJson | 6.21.5 |
| Firmware program size | 977,645 bytes / 3,342,336-byte app partition (29.3%) |
| Static RAM usage | 59,364 bytes / 327,680 bytes (18.1%) |

Static RAM usage does not include runtime allocations, task stacks, or TLS
buffers. Firmware and bootloader images were generated successfully.

## Automated native checks — passed

Command: `python3 scripts/test_native.py`

**416 assertions passed:**

- 109 portable-core assertions: configuration validation, supported keyboard
  settings, exact MQTT command payload, Wi-Fi retry and fallback lifecycle, and
  rollover-safe timers.
- 307 assertions across ten USB scenarios, compiling the actual production
  `src/usb_wake.cpp` against small test doubles: descriptor setup, unarmed or
  unavailable USB, rejected wake, successful resume, resume timeout, all six
  keys, endpoint timeout, ambiguous transfer failure, release retry across
  reconnect, and timer rollover.

The native build uses C++11 with `-Wall -Wextra -Wpedantic -Werror`.

## Portal and integration checks — passed

- `python3 scripts/embed_web.py --check`: generated firmware header exactly
  matches the editable HTML source.
- JavaScript syntax check with Node.js.
- Mock DOM/fetch checks for credentials, CSRF, initial setup, suspended USB,
  busy state, failed saves, and save/restart handoff.
- API contract review against the actual HTTP routes and JSON parser.
- `git diff --check`.

No rendered screenshot was produced because a browser engine was unavailable
in the validation environment.

## Hardware validation still required

No physical ESP32-S3 or target Windows PC was attached. Actual AP radio behavior,
NVS power-cycle durability, broker/TLS connectivity, USB enumeration and physical
sleep/hibernation wake were not exercised on hardware. Native USB tests validate
control flow, not Windows or motherboard wake support.

Follow [HARDWARE_TESTS.md](HARDWARE_TESTS.md) on the intended board and PC before
relying on unattended remote wake.
