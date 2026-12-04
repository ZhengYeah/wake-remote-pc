# Wake Remote PC

An ESP32-S3 receives a wake command over MQTT and sends a short USB keyboard
press to a Windows PC. The board stays online while the PC sleeps or hibernates,
so you can wake the PC before connecting with your remote desktop application.

Wi-Fi, MQTT, and keyboard settings are configured in a local web interface and
saved in ESP32 nonvolatile storage. No credentials need to be compiled into the
firmware.

## Hardware and compatibility

The supplied PlatformIO target is **ESP32-S3-DevKitC-1**, using its **native USB
port** as the keyboard connection. The original ESP32/WROOM-32 and the
ESP32-C3's USB Serial/JTAG interface do not provide the native USB HID device
interface this firmware needs. ESP32-S2 also has USB device hardware, but this
project's supplied build target and pin defaults are for ESP32-S3.

You need:

- An ESP32-S3-DevKitC-1 and a USB **data** cable.
- An always-on power source for the board.
- A 2.4 GHz Wi-Fi network available while the PC is asleep.
- An MQTT broker reachable by both the board and your remote MQTT client.
- A PC whose USB controller, firmware, and Windows configuration support waking
  from the intended power state using a USB keyboard.

Connect the board's **native USB/OTG port to the target PC**. The separate
**USB-to-UART port is for flashing, logs, and independent power**; it
does not present the keyboard to Windows. On the official DevKitC-1, Espressif
supports powering through either USB port or both. **For deployment, connect an
independent, always-on USB power supply to the UART connector.** The firmware
advertises a self-powered USB device so that its Wi-Fi radio does not rely on
the suspended host's USB power budget. Check the power arrangement for the exact board revision or clone you
use; do not combine arbitrary 5 V pin supplies with USB power. [1]

**Hibernation wake is a hardware capability, not something firmware can
guarantee.** Windows and the host controller must arm USB remote wake before
suspending the device, and the USB connection must remain wake-capable. A powered
board alone cannot make an unsupported S4 USB controller wake the PC. Test sleep
and explicit hibernation separately. [2][3]

## What is implemented

| Requirement | Behavior |
| --- | --- |
| First setup | With no Wi-Fi configuration, the board starts `ESP32_Config`. |
| Saved network unavailable | It starts the setup AP after approximately 30 seconds and continues retrying the saved network. |
| Successful Wi-Fi connection | It stops broadcasting the setup AP. The authenticated settings page remains available at the board's LAN IP. |
| Later Wi-Fi outage | After approximately 30 seconds offline, the setup AP reappears. It closes automatically when Wi-Fi returns. |
| MQTT setup | Broker hostname/address, port, username, password, TLS CA certificate, and topic prefix are configurable in the web page. |
| Persistent settings | Wi-Fi, MQTT, keyboard settings, and the generated device access key survive power cycles in Preferences/NVS. |
| USB wake | A short configurable keyboard press, with explicit USB remote-wakeup signaling when the host has suspended and armed the device. |
| Recovery | Hold BOOT for 10 seconds while firmware is running, then release it to restart with cleared configuration and a fresh access key. |

AP shutdown depends on **Wi-Fi connection**, not MQTT success. A broker outage or
incorrect MQTT password does not reopen the AP while Wi-Fi remains connected;
correct MQTT settings through the board's LAN address.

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

No PSRAM is required. Keep USB CDC on boot disabled: in the pinned Arduino core,
enabling it starts USB before `setup()`, which prevents the firmware from first
setting its remote-wake descriptor attributes. [4]

From the project directory:

```sh
pio run -e esp32-s3
pio run -e esp32-s3 -t upload
pio device monitor -b 115200
```

For the initial flash and serial monitor, connect the **USB-to-UART connector** to
the development computer. If several serial devices are attached, select the
correct port explicitly, for example on Windows:

```powershell
pio run -e esp32-s3 -t upload --upload-port COM5
pio device monitor --port COM5 --baud 115200
```

If your board requires manual download mode, hold BOOT, tap RESET, then release
BOOT before uploading. That bootloader procedure is distinct from the firmware's
10-second factory-reset action.

After flashing, connect the **native USB connector** to the PC you want to wake.
Use the UART connector for logs or independent power as appropriate.

## Configure the device

1. Open the UART serial monitor at 115200 baud and reset the board. Record its
   generated 24-character hexadecimal access key. The key is saved and reused
   on later boots; it is not a public default password.
2. Join **`ESP32_Config`** with that key as the Wi-Fi password. Your phone or
   laptop may warn that the network has no Internet access; stay connected.
3. Open **http://192.168.4.1/**. If a captive-portal window does not appear, enter
   this address directly using HTTP.
4. Sign in with username **`admin`** and the same generated device access key.
5. Enter your Wi-Fi SSID and password. Hidden networks can be entered by name.
6. Enter your MQTT broker settings and choose the wake key. For an Internet
   broker, keep TLS enabled and provide the broker's trusted root CA certificate
   in PEM format. Use the broker's TLS hostname, not a URL with `mqtt://` or
   `https://`.
7. Save the configuration. The board reboots after approximately two seconds
   and connects using the saved settings. After connecting, it turns off
   `ESP32_Config`.
   Find its LAN IP in the serial output or router DHCP client list, and open
   `http://<board-ip>/` for later changes.

Default MQTT port is **8883** with TLS enabled. Plain MQTT is available for a
trusted LAN broker, commonly on **1883**. Choose the port matching your broker;
changing the number alone does not enable or disable TLS. TLS verifies the
server's certificate and hostname and requires a valid clock obtained through
SNTP. A missing CA, inaccessible time service, expired certificate, or hostname
mismatch prevents the connection; the firmware does not bypass verification.

You can leave the MQTT host empty to finish Wi-Fi setup first and configure MQTT
later over the LAN. Blank stored password fields in the form mean **keep the
saved value**; use the corresponding clear control when you intentionally want
to remove a saved credential. Passwords are not returned in the status/config
response.

The local portal uses HTTP Digest authentication. Keep it on a network you trust
and do not forward its HTTP port to the Internet. Only the outbound MQTT connection
is needed for remote operation. Preferences persistence does not, by itself,
provide flash encryption against physical extraction. [5]

### Keyboard options

| Setting | Values |
| --- | --- |
| Key | `SHIFT` (default), `CTRL`, `ALT`, `SPACE`, `ENTER`, `F13` |
| Hold duration | 20–500 ms; default 100 ms |
| Minimum interval between accepted wake requests | 5 seconds |

The default `SHIFT` press avoids typing a character into the active application.
If the PC is already awake, the selected key is still sent; `SPACE` or `ENTER`
can therefore interact with whatever application currently has focus. The
firmware releases the key after the selected hold interval. If USB disappears
during a key sequence, it keeps an all-keys-up report pending and blocks further
presses until that release can be delivered.

The portal's **Send wake command** button tests the same USB path locally,
independently of the MQTT broker. It uses the **saved** key settings; save any
edits before testing a different key or hold duration.

## Prepare Windows

First verify that Windows sees the native USB connection as a keyboard. In
Device Manager, inspect the relevant **HID Keyboard Device** and use device
properties or disconnect/reconnect to identify the ESP32 if several keyboards
are listed.

Open an elevated PowerShell or Command Prompt:

```powershell
powercfg /a
powercfg /devicequery wake_programmable
powercfg /devicequery wake_armed
```

If the ESP32 keyboard is listed as wake-programmable but is not armed, enable
it using the **exact device name returned on your machine**, including any
numbered suffix:

```powershell
powercfg /deviceenablewake "HID Keyboard Device"
powercfg /devicequery wake_armed
```

The quoted name is an example, not an identifier guaranteed for this device.
The same option is available, when supported, in the device's **Power
Management → Allow this device to wake the computer** setting. Also check the
PC firmware's USB/keyboard wake options and whether the selected USB port stays
wake-capable in sleep and hibernation. Microsoft's power-management references
describe the state and device checks. [2][6]

Test **Sleep** first. Then test an explicit **Hibernate** transition from the
Windows power menu. If Hibernate is unavailable, an administrator can enable
hibernation with `powercfg /hibernate on`; `powercfg /a` explains which states the
machine supports. Ordinary shutdown / Fast Startup is a different test and is
not a promised wake target. [2]

After a successful test, inspect:

```powershell
powercfg /lastwake
```

Keep your remote desktop software configured to start and be reachable after
resume. This project provides the wake trigger; Windows login and remote desktop
connectivity are handled by your existing software.

## Wake over MQTT

By default the device uses this topic prefix:

```text
wake-remote-pc/<12-hex-device-id>
```

The exact prefix is shown in the configuration page and can be changed there.
Use a unique prefix for each board.

| Topic suffix | Direction | Payload / meaning | Retained |
| --- | --- | --- | --- |
| `/command` | Remote client → ESP32 | Exactly `wake`, case-sensitive, with no newline | **No** |
| `/status` | ESP32 → subscribers | `online` when connected; MQTT will `offline` if the connection is lost | Yes |
| `/result` | ESP32 → subscribers | JSON outcome containing `ok`, `code`, and `message` | No |

For example, using Mosquitto command-line clients and the real prefix printed by
your board:

```sh
mosquitto_sub -h mqtt.example.com -p 8883 --cafile broker-ca.pem -u remote-client -P "YOUR_PASSWORD" -t "wake-remote-pc/001122aabbcc/status" -t "wake-remote-pc/001122aabbcc/result" -v
```

In another terminal:

```sh
mosquitto_pub -h mqtt.example.com -p 8883 --cafile broker-ca.pem -u remote-client -P "YOUR_PASSWORD" -t "wake-remote-pc/001122aabbcc/command" -m wake -q 0
```

Replace the example hostname, account, password, certificate path, and device ID.
**Do not add `-r`.** The command must not be retained. The firmware rejects
retained subscription deliveries, uses a clean MQTT session with a QoS 0
subscription, accepts only the exact payload `wake`, and applies a 5-second
cooldown. There is no request-ID deduplication: a repeated valid publish after
the cooldown can trigger another key press. MQTT 3.1.1 brokers clear the RETAIN
flag when forwarding a live publication to an established subscription, so
publishers must also obey the nonretained-command rule. [7]

If a retained command was accidentally stored, clear it before future use:

```sh
mosquitto_pub -h mqtt.example.com -p 8883 --cafile broker-ca.pem -u remote-client -P "YOUR_PASSWORD" -t "wake-remote-pc/001122aabbcc/command" -r -n
```

Use broker ACLs so the ESP32 account can subscribe to its command topic and
publish only its status/result topics, while the remote control account can
publish the command. No inbound router port forwarding to the ESP32 or PC is
needed for the MQTT wake path.

`online` means the **ESP32 MQTT client** is connected, not that Windows is awake.
A command outcome reports USB-side processing; it is not a Windows boot, login,
or RDP-readiness acknowledgement. Check the PC through your remote desktop
client after allowing time for resume.

A successful USB report sequence has a result such as:

```json
{"ok":true,"code":"key_sent","message":"Key-down and key-up reports were delivered. PC readiness is not confirmed."}
```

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
| No `ESP32_Config` network | The board may already be connected to its saved Wi-Fi. Use its LAN IP. With invalid saved Wi-Fi, wait roughly 30 seconds for fallback. |
| Cannot join setup Wi-Fi | Read the saved device access key through the UART connector at 115200 baud. |
| Saved Wi-Fi is wrong | Reconnect to the fallback AP and correct it. The board keeps trying the saved network. |
| MQTT stays disconnected | Verify hostname, TLS switch, port, root CA, credentials, broker ACL, and SNTP connectivity. |
| No keyboard in Windows | Use the native USB/OTG connector and a data cable; the UART connector alone cannot expose the HID keyboard. |
| Works awake, fails asleep | Check whether the host armed remote wake, the board stayed online, and the particular PC port supports the intended sleep state. |
| Sleep works, hibernate fails | Investigate motherboard/USB-controller S4 support. A successful sleep test does not establish hibernation support. |
| Board disappears from MQTT during hibernation | Its power source may have turned off. Provide board-supported independent power. |
| Repeated requests appear ignored | Wait at least 5 seconds and publish exactly `wake` with retain disabled. |

To erase saved settings, **hold BOOT for 10 seconds after the firmware has
started**, release it, and follow the new setup log. The firmware waits for BOOT
to be released before restarting. This also rotates the device access key. Do
not hold BOOT while pressing RESET for this action; that enters the ROM download
mode instead.

## Source and testing

The project separates portable validation/connectivity logic from ESP32
networking and USB integration:

| File | Responsibility |
| --- | --- |
| `src/main.cpp` | Startup, authenticated HTTP API, Wi-Fi/AP lifecycle, command coordination, and reset button. |
| `src/usb_wake.cpp` | USB descriptor, suspend/resume handling, remote wake, key sequence, and release recovery. |
| `src/mqtt_service.cpp` | Background MQTT task, TLS, reconnects, command validation, status, and results. |
| `src/config_store.cpp` | Versioned single-record NVS settings and safe credential updates. |
| `src/wake_core.cpp` | Hardware-independent settings validation and connectivity policy. |
| `web/index.html` | Editable HTML/CSS/JavaScript source for the configuration portal. |
| `include/web_portal.h` | Generated portal header; served directly from the firmware. |
| `scripts/embed_web.py` | Regenerates the portal header or checks that it matches its HTML source. |
| `include/settings.h` | Device-wide constants, AP SSID, timings, and reset pin. |
| `tests/test_core.cpp` | Native tests for portable logic. |
| `tests/test_usb_wake.cpp` | USB state-machine tests using host-side USB stubs. |

Run the native tests with a C++ compiler and Python 3:

```sh
python3 scripts/test_native.py
```

To change the web interface, edit `web/index.html`, regenerate the embedded
header, and verify that the two files are synchronized:

```sh
python3 scripts/embed_web.py
python3 scripts/embed_web.py --check
```

Keep both the HTML source and generated header with your changes. A normal
firmware build uses the existing header and does not require a frontend build
toolchain. During a brief HID key transition, the main loop defers blocking
HTTP work so the key release can complete promptly.

Then compile the firmware with `pio run -e esp32-s3`. A successful host test or
firmware build does not establish physical USB wake support on a particular PC.
Use [the hardware acceptance procedure](docs/HARDWARE_TESTS.md) to validate your
board, host, power supply, and network together.

### Local HTTP API

The browser interface uses these endpoints, protected by HTTP Digest
authentication. Mutating requests also require the `X-CSRF-Token` returned by
`GET /api/config` or `GET /api/status`.

| Method and path | Purpose |
| --- | --- |
| `GET /api/config` | Public configuration fields, saved-password indicators, and current CSRF token. |
| `GET /api/status` | Wi-Fi, MQTT, USB, and last wake-result state. |
| `POST /api/config` | Validate a complete settings JSON object, save it, and schedule restart. |
| `POST /api/wake` | Request a key sequence; accepted requests return HTTP 202. |
| `POST /api/reboot` | Restart using saved settings; accepted requests return HTTP 202. |

An HTTP 202 response means the request was accepted. Poll status for the later
USB outcome; it is not confirmation that Windows resumed.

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
