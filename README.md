# Wake Remote PC

**ESP-IDF firmware for ESP32-S3**. The ESP32 stays connected to Wi-Fi and
MQTT, receives the command `wake`, and sends a USB keyboard press to your PC.

A simple MQTT client is included in `docs/wake-mqtt-client.html`. 
Configure the broker hostname, TLS port, etc.
Then you can send a wake command to the ESP32 device to wake your PC. 

[![Usage framework](./docs/usage-framework.png)](./docs/usage-framework.png)

## 1. Flash the firmware

### Option 1: Use the online Flash tool

Open [https://zhengyeah.github.io/wake-remote-pc/](https://zhengyeah.github.io/wake-remote-pc/) with a desktop browser that supports WebUSB, such as Chrome or Edge.
Follow the instructions to select the board, choose the firmware binary, and flash it over USB.

### Option 2: Use the ESP-IDF Platform

1. Install ESP-IDF **v5.5.6** using Espressif's installation tools or the ESP-IDF
   extension's setup workflow.
2. Open the project directory in the **ESP-IDF terminal**, where `idf.py --version`
   reports ESP-IDF v5.5.6.
3. Build with the ESP32-S3 target: 

   ```powershell
   idf.py set-target esp32s3
   idf.py build
   ```
4. Flash, replacing `COM5` with the board's programming port:

   ```powershell
   idf.py -p COM5 flash
   ```
Or with the GUI: **Project → Set Target → esp32s3**, then **Build → Flash (choose UART)**.
This firmware is supposed to be compatible with ESP32-S2, you can choose the S2 target if you have that board.

## 2. Configure the device

Plug the ESP32 into a USB port on your PC.

1. On a new device (remote phone), join **ESP32_Config**, initially open, and open
   **http://192.168.4.1/**.
2. Choose a **2.4 GHz Wi-Fi** network or enter its name manually. For a personal
   network, enter the network password.
   Selecting an enterprise network from the scan opens the **Enterprise Wi-Fi** section automatically,
   where you can enter the username and password.
3. Set a **setup Wi-Fi password** to protect ESP32_Config.
4. Enter MQTT settings. Use the broker hostname
   and TLS TCP port (usually 8883), and paste its trusted root CA PEM certificate.
5. Select **Save & restart**. Rejoin ESP32_Config using the setup password, or
   visit the board's IP on the selected network.

ESP32_Config **remains available** after the station connects.
You can rejoin it to change settings or check status,
or forget it to avoid accidental connections.

Hold **BOOT for ten seconds while the firmware is running**, then release it to
clear application settings. 

## 3. Send a wake command

You can use [the browser MQTT client](docs/wake-mqtt-client.html) included in the `docs` directory. 
The **browser** connects to a WebSocket endpoint such as
`wss://your-broker:8084/mqtt`; the **ESP32** connects using MQTT over TCP/TLS.
These ports differ but must lead to the same broker and topic namespace.

After sending a wake command, allow up to 30 seconds for the PC to wake.
The ESP32 accepts wake commands at least 30 seconds apart.

## Optional: Troubleshoot USB sleep behavior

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
| `resume_timeout` | The ESP32 requested a wake, but USB did not resume within 30 seconds. |
| `release_pending` | Key-up is still owed; new presses are blocked until release succeeds. |

On Windows, identify the ESP32 device specifically, usually HID Keyboard Device. Useful commands:

```powershell
powercfg /a
powercfg /devicequery wake_armed
powercfg /devicequery wake_programmable
```

If programmable wake is supported, enable it in Device Manager. 

## Optional: Project map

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

The coordinator polls USB at short intervals; HTTP, Wi-Fi and MQTT use separate tasks. 
Slow HTTP bodies, broker connections and Wi-Fi scans cannot block that coordinator. 

## Optional: HTTP API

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

## References

- [ESP-IDF v5.5.6](https://github.com/espressif/esp-idf/releases/tag/v5.5.6)
- [esp_tinyusb 2.2.1: callbacks, descriptors and VBUS sensing](https://components.espressif.com/components/espressif/esp_tinyusb/versions/2.2.1/readme)
- [Espressif USB device documentation](https://docs.espressif.com/projects/esp-usb/en/latest/esp32s3/usb_device.html)
- [ESP-MQTT v5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-reference/protocols/mqtt.html)
- [Microsoft powercfg reference](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/powercfg-command-line-options)

## License

MIT, retaining the original project's license. See [LICENSE](LICENSE).
