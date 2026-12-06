# Wake Remote PC — ESP-IDF

Native **ESP-IDF firmware for ESP32-S3**. The ESP32 stays connected to Wi-Fi and
MQTT, receives the exact command `wake`, and sends a USB keyboard press to your
PC. The configuration portal and browser MQTT client remain compatible with the
Arduino version.

This port replaces Arduino's USB, Wi-Fi, web-server, MQTT and storage wrappers
with ESP-IDF APIs. It uses a **HID-only USB boot keyboard**, Espressif's
`esp_tinyusb` component, and direct TinyUSB state queries. USB event counters
help diagnose a PC that disconnects the device when entering sleep.

**A completed build does not establish USB wake support on your physical PC.**
Check sleep and hibernation separately using [the hardware procedure](docs/HARDWARE_TESTS.md).
The firmware requests remote wake only when the keyboard is enumerated,
suspended, and armed by the USB host. It cannot resume a genuinely disconnected bus.

## Supported build

| Component | Pinned version / setting |
| --- | --- |
| Target | ESP32-S3 with native USB OTG; at least 4 MB flash |
| ESP-IDF | **v5.5.6**; manifest accepts the 5.5 release series |
| Espressif USB integration | `espressif/esp_tinyusb` **2.2.1** |
| TinyUSB | `espressif/tinyusb` **0.19.0~3** |
| MQTT | ESP-MQTT included with ESP-IDF |
| USB functions | One HID boot keyboard; no application CDC serial interface |
| Console | UART0, 115200 baud |
| Defaults | 4 MB flash configuration, no PSRAM required, USB bus-powered descriptor |

Use Espressif's **ESP-IDF VS Code extension** or an ESP-IDF command prompt.
Arduino IDE and PlatformIO are not needed for this version. Dependencies are
declared in `main/idf_component.yml`; the component manager downloads the exact
USB versions during configuration. USB callback ownership changed across releases,
so keep these pins unless deliberately updating and retesting the integration.

## Build and flash on Windows

1. Install ESP-IDF **v5.5.6** using Espressif's installation tools or the ESP-IDF
   extension's setup workflow. Install the ESP32-S3 tools.
2. Open the project directory in the **ESP-IDF terminal**, where `idf.py --version`
   reports ESP-IDF v5.5.6.
3. Build:

   ```powershell
   idf.py set-target esp32s3
   idf.py build
   ```

4. Flash, replacing `COM5` with the board's programming port:

   ```powershell
   idf.py -p COM5 flash
   ```

For a board with a USB-to-UART connector, the UART console is available with:

```powershell
idf.py -p COM5 monitor
```

Exit the monitor with **Ctrl+]**. A combined `idf.py -p COM5 flash monitor` is
convenient when using the UART bridge.

### One USB connector and no RESET button

The running firmware exposes a keyboard, so its native USB port **does not remain
a serial COM port**. To flash through that connector:

1. Disconnect USB power.
2. Hold **BOOT** while reconnecting the USB data cable.
3. Release BOOT and select the newly appearing bootloader COM port.
4. Run `idf.py -p COM5 flash` with that port.
5. If the board remains in download mode, unplug/replug without holding BOOT.

Use the web portal for runtime diagnostics. An external 3.3 V UART adapter is
optional; application USB serial is deliberately absent from the default build.
If the board has neither BOOT nor RESET, use its manufacturer's documented
download-mode procedure; pin layouts differ.

### Preserve existing settings

The port reads the same **schema 1 JSON blob**, NVS namespace `wakepc`, key
`config`, as the original project. `partitions.csv` keeps NVS at **0x9000** with
size **0x5000**. Device ID formatting is preserved, keeping the default topic stable.

Use ordinary `idf.py flash` for migration. **Do not run `erase-flash` if you want
to keep saved credentials.** An existing custom partition layout may need a
separate migration. Flash the complete ESP-IDF build (bootloader, partition
table, application), rather than only replacing an Arduino application image.
The application never automatically erases NVS because initialization failed.

## Configure the device

The current upstream project's setup behavior is retained:

1. On a new device, join **ESP32_Config**, initially open, and open
   **http://192.168.4.1/**. There is **no device-key login**.
2. Choose a home **2.4 GHz Wi-Fi** network and enter its password.
3. Set an **8–63-character setup Wi-Fi password** to protect ESP32_Config.
4. Enter MQTT settings. For Internet use, enable TLS, use the broker hostname
   and TLS TCP port (usually 8883), and paste its trusted root CA PEM certificate.
5. Select **Save & restart**. Rejoin ESP32_Config using the setup password, or
   visit the board's home-network IP.

ESP32_Config **remains available** after the station connects, as in the current
repository. Captive DNS listens on the AP address. The portal is also reachable
on the LAN. The page uses per-boot CSRF tokens for mutations; there is no separate
HTTP account login. Limit access to your trusted networks.

Blank stored password fields mean **keep the saved value**. Explicit clear
controls apply to Wi-Fi/MQTT passwords; the setup Wi-Fi password cannot be
cleared through the form. MQTT can be configured later by leaving the broker
hostname empty. CA hostname and date checks remain enabled; MQTT TLS waits for
SNTP time before connecting.

Hold **BOOT for ten seconds while the firmware is running**, then release it to
clear application settings. This differs from holding BOOT during power-up to
enter the ROM bootloader. The reset GPIO can be changed or disabled in menuconfig.

## Send a wake command

Keep using [the browser MQTT client](docs/wake-mqtt-client.html), MQTTX, or another
MQTT client. The **browser** connects to a WebSocket endpoint such as
`wss://your-broker:8084/mqtt`; the **ESP32** connects using MQTT over TCP/TLS.
These ports differ but must lead to the same broker and topic namespace.

| Topic | Payload / behavior | Retained |
| --- | --- | --- |
| `<prefix>/command` | Exactly four ASCII bytes: `wake` | **Off** |
| `<prefix>/status` | `online`; Last Will `offline` | Yes |
| `<prefix>/result` | JSON with `ok`, `code`, `message` | No |

Default prefix: `wake-remote-pc/<12-hex-device-id>`. The configuration page shows
the actual prefix. Subscribe to `/result` before publishing. Use **QoS 0** for
commands. Clean sessions, a QoS 0 subscription, bounded request queues, and a
five-second cooldown avoid an offline backlog or repeated presses. Retained
messages delivered when subscribing are rejected; always leave Retain off at
the publisher as well. MQTT 3.1.1 does not preserve that flag for every live
delivery, so the device cannot detect every retained publish made by an
already-connected publisher.

Example success:

```json
{"ok":true,"code":"key_sent","message":"USB resumed; key-down and key-up transfers completed. PC readiness is not confirmed."}
```

`online` describes the ESP32's MQTT connection. `key_sent` means both HID report
transfers completed. Neither confirms Windows or RDP readiness.

## Investigate the sleep problem

Open the setup page **from another device** and expand **USB sleep diagnostics**.
The same data is available at `http://<esp32-ip>/api/status`.

1. With the PC awake, confirm `usbMounted: true`.
2. Put the PC to sleep and observe `usbSuspended`, `usbRemoteWakeEnabled`,
   `usb.lastEvent`, `usb.unmountCount`, and `uptimeSeconds`.
3. If mounted + suspended + armed, publish one wake command.
4. Check the result and resume counter, then confirm Windows actually resumes.

| Observation | Interpretation / next step |
| --- | --- |
| Mounted, suspended, remote wake enabled | USB stack is ready to request remote wake. |
| Suspended, remote wake disabled | Host has not armed this device. Check its Windows power-management entry. |
| Unmounted; detach counter rises; uptime continues | USB stack saw a disconnect/reset path. Compare another USB port and USB power behavior. |
| Uptime restarts | MCU reset or power loss; check supply and UART reset reason. |
| `resume_timeout` | Wake was attempted but USB did not become ready within ten seconds. |
| `release_pending` | Key-up is still owed; new presses are blocked until release succeeds. |

On Windows, identify the ESP32 keyboard specifically (USB product name:
**Wake Remote PC Keyboard (ESP-IDF)**). Useful commands:

```powershell
powercfg /a
powercfg /devicequery wake_armed
powercfg /devicequery wake_programmable
```

If programmable wake is supported, enable it in Device Manager or use the exact
returned device name with **`powercfg /deviceenablewake "device name"`**. There is
no extra `a` in `deviceenablewake`. Recheck after installing the new USB descriptor;
Windows may create a different device entry.

## USB power configuration

Connect the **native USB/OTG data connector** to the target PC, not the board's
USB-to-UART connector. Default descriptors describe a bus-powered device drawing
up to 500 mA. This is a development-board default, not a claim of USB power
compliance: an always-on Wi-Fi radio exceeds standard USB suspend current limits.
The PC port must keep powering the board for this arrangement to work in practice.

For a properly designed independent always-on supply, select **Wake Remote PC →
USB device has a separate always-on power supply** in `idf.py menuconfig` and
configure the VBUS sense GPIO and actual VBUS current. A self-powered design
must sense the host's VBUS through an appropriate divider/comparator and avoid
back-powering it. ESP32 GPIOs are not 5 V tolerant. The code rejects missing or
conflicting VBUS pins. Follow your board's power schematic before combining supplies.

The supply arrangement and USB controller policy still matter with ESP-IDF.
Changing frameworks is a testable implementation change, not a guaranteed cure
for a host that disconnects the USB bus during sleep.

## Project map

| File | Responsibility |
| --- | --- |
| `main/app_main.cpp` | Startup, wake queue, cooldown/expiry, reset/restart coordination. |
| `main/usb_wake.cpp` | Boot descriptors, native USB events, remote wake, confirmed key-down/up, release recovery. |
| `main/network.cpp` | AP+STA, reconnects, asynchronous scans, SNTP, AP DNS task. |
| `main/mqtt_service.cpp` | ESP-MQTT, TLS, subscription acknowledgement, status/results. |
| `main/mqtt_command.cpp` | Bounded MQTT fragment assembly and exact command validation. |
| `main/captive_dns.cpp` | Bounded captive DNS packet parsing and responses. |
| `main/config_store.cpp` | Schema 1 NVS compatibility, strict JSON, credential updates. |
| `main/web_server.cpp` | Native HTTP server and the existing API. |
| `main/wake_core.cpp` | Portable settings validation and timing helpers. |
| `web/index.html` | Configuration UI; embedded by CMake automatically. |
| `docs/wake-mqtt-client.html` | Browser MQTT client. |
| `sdkconfig.defaults`, `main/Kconfig.projbuild` | Defaults and board-specific choices. |

The coordinator polls USB at short intervals; HTTP, Wi-Fi and MQTT use separate
tasks. Slow HTTP bodies, broker connections and Wi-Fi scans cannot block that
coordinator. No Arduino libraries or generated portal header are needed.
The factory application partition is 3 MiB; this version does not implement OTA.

## HTTP API

Existing endpoints and public field names are retained. Responses omit passwords.
`X-CSRF-Token` is required for POST; obtain it from GET config/status. No CORS
allowance is enabled for other origins.

| Method / path | Purpose |
| --- | --- |
| `GET /api/config` | Settings without secrets, saved-password indicators, CSRF token. |
| `GET /api/status` | Wi-Fi/MQTT/USB state, last result, uptime, nested USB diagnostics. |
| `POST /api/wifi/scan` | Start/reuse a bounded asynchronous Wi-Fi scan. |
| `GET /api/wifi/scan` | Poll scan state and networks. |
| `POST /api/config` | Validate/save settings; 202 means saved and restarting. |
| `POST /api/wake` | Queue wake; 202 means queued, then poll status for the result. |
| `POST /api/reboot` | Restart after a two-second grace period. |

Common result codes remain `key_sent`, `wake_not_armed`, `usb_not_mounted`,
`resume_timeout`, `keyboard_not_ready`, `key_transfer_failed`, `release_pending`,
`usb_busy`, `ignored_command`, `cooldown`, and `expired_command`.
`remote_wake_failed` means the USB stack refused the resume signal.

## Verification

With ESP-IDF exported, a host C/C++ compiler, Python 3 and Node.js:

```sh
python scripts/test_native.py
node --test tests/test_portal.cjs tests/test_mqtt_client.cjs
idf.py build
```

Host tests exercise actual parser/state-machine code with narrow hardware/NVS
stubs. They do not emulate USB electrical behavior, Wi-Fi RF, a real TLS broker,
or Windows power policy. See [BUILD_REPORT](docs/BUILD_REPORT.md) for validation
performed and [HARDWARE_TESTS](docs/HARDWARE_TESTS.md) for remaining physical checks.

## References

- [ESP-IDF v5.5.6](https://github.com/espressif/esp-idf/releases/tag/v5.5.6)
- [esp_tinyusb 2.2.1: callbacks, descriptors and VBUS sensing](https://components.espressif.com/components/espressif/esp_tinyusb/versions/2.2.1/readme)
- [Espressif USB device documentation](https://docs.espressif.com/projects/esp-usb/en/latest/esp32s3/usb_device.html)
- [ESP-MQTT v5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-reference/protocols/mqtt.html)
- [Microsoft powercfg reference](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/powercfg-command-line-options)

## License

MIT, retaining the original project's license. See [LICENSE](LICENSE).
