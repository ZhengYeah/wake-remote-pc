# ESP-IDF port — build and validation report

Validated **6 December 2026**. All results here were observed in the build
workspace. Physical ESP32/Windows testing was not available.

## Source and dependency identity

- Upstream: https://github.com/ZhengYeah/wake-remote-pc
- Starting revision: `87b39704ae8b45a5ea83f15a03a6b61845d19be4`
- Local branch: `esp-idf-port`; no GitHub push or pull request was performed.
- Framework: ESP-IDF **v5.5.6**, source commit
  `880a203ae603d08a94d06aa01e0d6761958e5e9e`, with its pinned submodules.
- USB integration: `espressif/esp_tinyusb` **2.2.1**, source commit
  `8e779566ef71d43928cbf7e125e8eb54bab3f542`.
- TinyUSB: `espressif/tinyusb` **0.19.0~3**, source commit
  `ab4a1817907ed865b10a712b5e03e5e0a9902df5`.
- ESP-MQTT submodule: `0e9ec171b448db2101ea537300976b7ffe595941`.
- `dependencies.lock` records managed-component hashes and the resolved IDF version.

## Actual target compilation — PASS

Commands executed after exporting the installed ESP-IDF environment:

```sh
idf.py set-target esp32s3
idf.py reconfigure build size
idf.py build size
```

The final incremental check confirmed that the packaged binaries correspond to
the final source files, including the settings-write barrier, explicit USB
detach before reboot, and cross-task suspend timestamp fix.

| Item | Result |
| --- | --- |
| Target | ESP32-S3, native USB OTG |
| Flash defaults | DIO, 80 MHz, 4 MB; no PSRAM |
| Application partition | 3,145,728 bytes (3 MiB), offset 0x10000 |
| Application .bin | 972,064 bytes |
| Partition occupied | 30.90% |
| Partition free | 2,173,664 bytes (69.10%) |
| Application SHA-256 | `f756618277c4de58fd991c2ffd07d7c55ce25fd3f2d8e4f981b6525a99a00bdf` |
| Build result | Complete bootloader, partition table, ELF and application binary |
| Final project compiler warnings/errors | None in the final build log |

The linker size summary describes static sections; it does not establish runtime
heap headroom under TLS/HTTP load. The application binary size includes padding
and can differ from the size tool's ELF section total.

## Host regression tests — PASS

Commands:

```sh
python scripts/test_native.py
node --test tests/test_portal.cjs tests/test_mqtt_client.cjs
```

| Suite | Observed result |
| --- | --- |
| Portable validation/timers | 124 checks passed |
| NVS/configuration with ESP-IDF's real cJSON | 280 checks passed |
| USB state machine with hardware doubles | 16 scenarios / 266 assertions passed |
| HTTP route handlers with SDK transport doubles | 83 checks passed |
| MQTT command assembly and captive DNS parser | Passed; ASan/UBSan run also passed |
| Configuration page and browser MQTT client | 38 tests passed |
| Git whitespace/error check | `git diff --check` passed |

The USB scenarios cover descriptor fields, direct-vs-event state disagreement,
unarmed wake refusal, minimum suspend duration, resume/endpoint timeouts, all six
keys, failed transfers, pending release across reconnection, late/synchronous
completion callbacks, timer rollover, HID control requests, terminal detach
before restart and a stale coordinator timestamp.

The config/HTTP suites cover legacy schema-1 data, password preservation/clear,
secret redaction, type/bounds validation, embedded NUL and duplicate JSON keys,
trailing data, failed NVS operations, CSRF, size/MIME/timeout handling, reset-vs-save
ordering and refusal to write settings while the USB/settings barrier is held.

The MQTT/DNS tests use the production parser code. They exercise fragmented
payloads, exact byte matching, retained subscription replay rejection, invalid
offsets/lengths, oversize input and bounded DNS packet handling. Sanitizer leak
checking was disabled because LeakSanitizer cannot operate under the workspace's
ptrace environment; AddressSanitizer and UndefinedBehaviorSanitizer remained active.

GitHub Actions was updated to build with ESP-IDF v5.5.6 and run the native/browser
suites. That remote workflow was **not executed** because no changes were pushed.

## Compatibility and intentional differences

- Existing MQTT topic suffixes and payloads, public HTTP fields, portal password
  semantics and browser client are retained.
- Original NVS schema/key/namespace and default NVS offset/size are retained.
  Migration was tested with simulated NVS records; physical in-place migration
  must still be checked on the board.
- Current upstream always-on setup AP and no-login portal behavior are retained.
- HID-only boot keyboard replaces Arduino's HID integration. Application USB CDC
  is absent; use Wi-Fi diagnostics or UART0 logs. ROM USB download mode remains
  the flashing route on boards with a single USB connector.
- HTTP wake returns 202 for **queued** work; poll status for the actual USB result.
- Bus-powered 500 mA descriptor is the default instead of assuming a self-powered
  device. Self-powered mode requires explicit VBUS sensing and suitable hardware.
- Settings writes are serialized against USB sequences. Restart explicitly detaches
  USB, waits 100 ms, then resets, so a pending key release is not silently discarded.

## Not established by this validation

No real board, broker credentials or Windows USB bus were available. These checks
therefore do not prove physical enumeration, Wi-Fi association, a live TLS/MQTT
session, brownout resilience, RF/heap performance, or sleep/hibernate wake support.

An ordinary keyboard working on the same PC supports testing this port, but does
not prove that the original symptom was solely an Arduino framework bug. If this
port still records an unmount while uptime continues, use the added event counters
and the procedure in HARDWARE_TESTS.md to investigate host/VBUS behavior.

A `key_sent` result confirms completed HID report transfers, not Windows resume,
login, desktop or RDP readiness. Full acceptance remains a physical test.
