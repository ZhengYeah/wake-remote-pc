# Wake Remote PC

An ESP32-S3 receives a wake command over MQTT and sends a short USB keyboard
press to a Windows PC. The board stays online while the PC sleeps or hibernates,
so you can wake the PC before connecting with your remote desktop application.

Wi-Fi, MQTT, and keyboard settings are configured in a local web interface and
saved in ESP32 nonvolatile storage. No credentials need to be compiled into the
firmware.

![Configure the ESP32-S3 locally, publish a wake command through the MQTT broker, and connect with a remote desktop app after the board wakes the Windows PC over native USB.](docs/usage-framework.png)

## Hardware and compatibility

The supplied PlatformIO target is **ESP32-S3**, using its **native USB port** as the keyboard connection. 

You need:

- An ESP32-S3 and a USB data cable (or port).
- An always-on power source for the board.
- A 2.4 GHz Wi-Fi network available while the PC is asleep.
- An MQTT broker reachable by both the board and your remote MQTT client.
- A PC whose USB controller, firmware, and Windows configuration support waking from the intended power state using a USB keyboard.

**Hibernation wake is a hardware capability, not something firmware can guarantee.** 
Test sleep and explicit hibernation separately.

## What is implemented

| Requirement | Behavior |
| --- | --- |
| First setup | The board starts the open `ESP32_Config` network. Choose a device Wi-Fi password when saving settings. |
| Device Wi-Fi | `ESP32_Config` remains visible on every boot, including while connected to home Wi-Fi. Join it and open `http://192.168.4.1/` to edit settings. |
| Saved network unavailable | The setup AP remains available using its saved password while the board retries the home network every 30 seconds. |
| Successful Wi-Fi connection | Both the setup AP and the board's LAN IP can reach the settings page without a page login. |
| MQTT setup | Broker hostname/address, port, username, password, TLS CA certificate, and topic prefix are configurable in the web page. |
| Persistent settings | Home Wi-Fi, device Wi-Fi password, MQTT, and keyboard settings survive power cycles in Preferences/NVS. |
| USB wake | A short configurable keyboard press, with explicit USB remote-wakeup signaling when the host has suspended and armed the device. |
| Recovery | Hold BOOT (if available) for 10 seconds while firmware is running, then release it to restart with cleared configuration. |

## Build and flash

Install [PlatformIO](https://docs.platformio.org/en/latest/core/installation/index.html)
or its VS Code extension. Open this directory as a PlatformIO project.

The project pins:

| Component | Version / setting |
| --- | --- |
| PlatformIO Espressif32 platform | [`6.12.0`](https://github.com/platformio/platform-espressif32/releases/tag/v6.12.0) |
| Arduino ESP32 core | `2.0.17`, supplied by that platform |
| Board | `esp32-s3-devkitc-1` |
| ArduinoMqttClient | `0.1.8` |
| ArduinoJson | `6.21.5` |
| USB mode | `ARDUINO_USB_MODE=0` — TinyUSB / USB OTG |
| USB CDC at boot | `ARDUINO_USB_CDC_ON_BOOT=0` — logs use UART |
| Serial monitor | `115200` baud |

From the project directory:

```sh
pio run -e esp32-s3
pio run -e esp32-s3 -t upload
pio device monitor -b 115200
```

For the initial flash and serial monitor, connect the **USB-to-UART connector** to the development computer. 
If several serial devices are attached, select the correct port explicitly, for example on Windows:

```powershell
pio run -e esp32-s3 -t upload --upload-port COM5
pio device monitor --port COM5 --baud 115200
```

If your board requires manual download mode, hold BOOT, tap RESET, then release BOOT before uploading. 
That bootloader procedure is distinct from the firmware's 10-second factory-reset action.

After flashing, connect the **native USB connector** to the PC you want to wake.
Use the UART connector for logs or independent power as appropriate.

## Configure the device

1. For first setup, power on the board and join **`ESP32_Config`** without a Wi-Fi password.
   Your phone or laptop may warn that the network has no Internet access; stay connected.
2. Open **http://192.168.4.1/**. The configuration page opens without a login or device key. If a captive-portal window does not appear, enter this address directly using HTTP.
3. Enter your home Wi-Fi SSID and password. Under **Device Wi-Fi**, choose a separate password for `ESP32_Config` using 8–63 printable ASCII characters.
4. Enter your MQTT broker settings and choose the wake key.
   For an Internet broker, keep TLS enabled and provide the broker's trusted root CA certificate in PEM format. 
   Use the broker's TLS hostname, not a URL with `mqtt://` or `https://`.
5. Save the configuration. The board reboots after approximately two seconds and connects using the saved settings.
   `ESP32_Config` stays visible and now requires your device Wi-Fi password.

To change settings later, join **`ESP32_Config`** with your device Wi-Fi password
and open **http://192.168.4.1/**. You do not need to find the board's LAN IP.
The page is also available at that LAN IP when connected to your home network.
After changing the device Wi-Fi password, forget the saved `ESP32_Config`
network on your phone or laptop if it cannot reconnect, then join with the new password.
Upgrading from firmware with a device key removes the old key while preserving saved Wi-Fi, MQTT, and keyboard settings.
Existing configurations without a device Wi-Fi password keep an open setup
network until the next settings save, which requires choosing that password.

You can leave the MQTT host empty to finish Wi-Fi setup first and configure MQTT later.
Blank stored password fields in the form mean **keep the saved value**; 
home Wi-Fi and MQTT have explicit clear controls. The device Wi-Fi password
can be changed but not cleared through the form. If forgotten, hold BOOT for
10 seconds while running, then release it to erase all settings and reopen setup.
Passwords are not returned in the status/config response.

### Keyboard options

| Setting | Values |
| --- | --- |
| Key | `SHIFT` (default), `CTRL`, `ALT`, `SPACE`, `ENTER`, `F13` |
| Hold duration | 20–500 ms; default 100 ms |
| Minimum interval between accepted wake requests | 5 seconds |

The default `SHIFT` press avoids typing a character into the active application.
If the PC is already awake, the selected key is still sent; 
`SPACE` or `ENTER` can therefore interact with whatever application currently has focus. 
The firmware releases the key after the selected hold interval. 
If USB disappears during a key sequence, it keeps an all-keys-up report pending and blocks further
presses until that release can be delivered.

The web portal's **Send wake command** button tests the same USB path locally,
independently of the MQTT broker. It uses the **saved** key settings; 
save any edits before testing a different key or hold duration.

## Prepare Windows

First verify that Windows sees the native USB connection as a keyboard. 
In Device Manager, inspect the relevant **HID Keyboard Device** and use device
properties or disconnect/reconnect to identify the ESP32 if several keyboards are listed.

## Wake over MQTT 

By default the device uses this topic prefix:

```text
wake-remote-pc/<12-hex-device-id>
```

The exact prefix is shown in the **configuration page** and can be changed there.
Use a unique prefix for each board.

| Topic suffix | Direction | Payload / meaning | Retained |
| --- | --- | --- | --- |
| `/command` | Remote client → ESP32 | Exactly `wake`, case-sensitive, with no newline | **No** |
| `/status` | ESP32 → subscribers | `online` when connected; MQTT will `offline` if the connection is lost | Yes |
| `/result` | ESP32 → subscribers | JSON outcome containing `ok`, `code`, and `message` | No |

The firmware rejects retained subscription deliveries, uses a clean MQTT session with a QoS 0 subscription, 
accepts only the exact payload `wake`, and applies a 5-second cooldown. 
`online` means the **ESP32 MQTT client** is connected, not that Windows is awake.
A command outcome reports USB-side processing; it is not a Windows boot, login, or RDP-readiness acknowledgement. 
Check the PC through your remote desktop client after allowing time for resume.

A successful USB report sequence has a result returned to the subscriber, such as:

```json
{"ok":true,"code":"key_sent","message":"Key-down and key-up reports were delivered. PC readiness is not confirmed."}
```

Make sure your MQTT client subscribes to the `/result` topic before publishing a command, or you may miss the outcome. 

Useful USB result codes are:

| Code | Meaning |
| --- | --- |
| `key_sent` | Key-down and key-up transfers completed. |
| `wake_not_armed` | USB is suspended, but the host did not enable remote wake. |
| `usb_not_mounted` | The native USB keyboard is not enumerated on the PC. |
| `resume_timeout` | Remote wake was requested, but USB did not resume within 10 seconds. |
| `keyboard_not_ready` | The HID endpoint did not become ready; no key was sent. |
| `key_transfer_failed` | Key-down was not confirmed; an all-keys-up report was delivered. |
| `release_pending` | USB key release remains pending; new key presses are blocked. |
| `usb_busy` | A key sequence or pending key release is already active. |
| `ignored_command` | The command was a retained subscription delivery or did not match the required payload. |
| `cooldown` | Another request was accepted less than 5 seconds ago. |
| `expired_command` | A queued request was not handled within 10 seconds and was discarded. |

## Recovery and troubleshooting

| Symptom | Check |
| --- | --- |
| No `ESP32_Config` network | The setup network should remain visible. Check power and restart the board; inspect the UART log if it still does not appear. |
| Cannot join setup Wi-Fi | Use the device Wi-Fi password, which is separate from the home Wi-Fi password. After changing it, forget the saved network and reconnect. First setup and factory reset use an open network. |
| Forgotten device Wi-Fi password | If the LAN portal is reachable, set a new device Wi-Fi password there. Otherwise hold BOOT for 10 seconds while running, then release it to clear all settings. |
| Saved Wi-Fi is wrong | Join `ESP32_Config` with its saved password and correct the home network settings at `http://192.168.4.1/`. |
| MQTT stays disconnected | Verify hostname, TLS switch, port, root CA, credentials, broker ACL, and SNTP connectivity. |
| No keyboard in Windows | Use the native USB/OTG connector and a data cable; the UART connector alone cannot expose the HID keyboard. |
| Works awake, fails asleep | Check whether the host armed remote wake, the board stayed online, and the particular PC port supports the intended sleep state. |
| Sleep works, hibernate fails | Investigate motherboard/USB-controller S4 support. A successful sleep test does not establish hibernation support. |
| Board disappears from MQTT during hibernation | Its power source may have turned off. Provide board-supported independent power. |
| Repeated requests appear ignored | Wait at least 5 seconds and publish exactly `wake` with retain disabled. |

## Source and testing

The project separates portable validation/connectivity logic from ESP32
networking and USB integration:

| File | Responsibility |
| --- | --- |
| `src/main.cpp` | Startup, HTTP API, Wi-Fi/AP lifecycle, command coordination, and reset button. |
| `src/usb_wake.cpp` | USB descriptor, suspend/resume handling, remote wake, key sequence, and release recovery. |
| `src/mqtt_service.cpp` | Background MQTT task, TLS, reconnects, command validation, status, and results. |
| `src/config_store.cpp` | Versioned single-record NVS settings and safe credential updates. |
| `src/wake_core.cpp` | Hardware-independent settings validation and connectivity policy. |
| `web/index.html` | Editable HTML/CSS/JavaScript source for the configuration portal. |
| `include/web_portal.h` | Generated portal header; served directly from the firmware. |
| `scripts/embed_web.py` | Regenerates the portal header or checks that it matches its HTML source. |
| `include/settings.h` | Device-wide constants, AP SSID, timings, and reset pin. |
| `tests/test_core.cpp` | Native tests for portable logic. |
| `tests/test_config_store.cpp` | Native checks for saved credentials, device Wi-Fi passwords, and configuration migration. |
| `tests/test_usb_wake.cpp` | USB state-machine tests using host-side USB stubs. |
| `tests/test_portal.cjs` | Portal form, password, status, and restart-flow checks using Node.js. |

Run the native tests with a C++ compiler and Python 3. Install the pinned
PlatformIO dependencies first so the configuration tests can use ArduinoJson:

```sh
pio pkg install -e esp32-s3
python3 scripts/test_native.py
```

A firmware build also installs those dependencies. Alternatively, set
`ARDUINOJSON_INCLUDE_DIR` to the `src` directory of ArduinoJson 6.21.5.

Run the portal checks with Node.js:

```sh
node --test tests/test_portal.cjs
```

To change the web interface, edit `web/index.html`, regenerate the embedded header, 
and verify that the two files are synchronized:

```sh
python3 scripts/embed_web.py
python3 scripts/embed_web.py --check
```

Keep both the HTML source and generated header with your changes. 
A normal firmware build uses the existing header and does not require a frontend build toolchain. 
During a brief HID key transition, the main loop defers blocking HTTP work so the key release can complete promptly.

Then compile the firmware with `pio run -e esp32-s3`. 
A successful host test or firmware build does not establish physical USB wake support on a particular PC.
Use [the hardware acceptance procedure](docs/HARDWARE_TESTS.md) to validate your board, host, power supply, and network together.

### Local HTTP API

The browser interface and these endpoints require no login or device key.
POST requests require the current boot's `csrfToken` in the `X-CSRF-Token`
header; the web interface fetches and sends it automatically. API clients can
obtain it from `GET /api/config` or `GET /api/status`. POST requests are rejected
while a restart is pending.

`apPassword` sets the device Wi-Fi password; an empty or omitted value keeps the
saved password. A settings save requires a device password if none is saved yet.
The GET configuration exposes only `apPasswordSet`, never the password itself.

| Method and path | Purpose |
| --- | --- |
| `GET /api/config` | Public configuration fields, saved-password indicators, and current CSRF token. |
| `GET /api/status` | Wi-Fi, MQTT, USB, and last wake-result state. |
| `POST /api/config` | Validate a complete settings JSON object, save it, and schedule restart. |
| `POST /api/wake` | Request a key sequence; accepted requests return HTTP 202. |
| `POST /api/reboot` | Restart using saved settings; accepted requests return HTTP 202. |

## References

1. [Espressif: ESP32-S3-DevKitC-1 hardware and power connections](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html).
2. [Microsoft: system power states](https://learn.microsoft.com/en-us/windows/win32/power/system-power-states).
3. [Microsoft: USB remote-wakeup arming](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-gipusb/ae68b1a7-c851-432c-80a0-4e092ccfd22e).
4. [Arduino ESP32 2.0.17: core startup](https://github.com/espressif/arduino-esp32/blob/2.0.17/cores/esp32/main.cpp), [USB events and descriptor setup](https://github.com/espressif/arduino-esp32/blob/2.0.17/cores/esp32/USB.cpp), and [HID report delivery](https://github.com/espressif/arduino-esp32/blob/2.0.17/libraries/USB/src/USBHID.cpp).
5. [Espressif: Preferences/NVS persistence](https://docs.espressif.com/projects/arduino-esp32/en/latest/tutorials/preferences.html).
6. [Microsoft: powercfg device queries](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/powercfg-command-line-options) and [deviceenablewake command reference](https://learn.microsoft.com/en-us/previous-versions/windows/it-pro/windows-server-2012-R2-and-2012/hh875530%28v%3Dws.11%29).
7. [OASIS: MQTT 3.1.1 specification, retained message handling](https://docs.oasis-open.org/mqtt/mqtt/v3.1.1/os/mqtt-v3.1.1-os.html) and [ArduinoMqttClient 0.1.8 API](https://github.com/arduino-libraries/ArduinoMqttClient/blob/0.1.8/src/MqttClient.h).

## License

MIT. See [LICENSE](LICENSE).
