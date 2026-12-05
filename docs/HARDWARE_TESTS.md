# Hardware acceptance tests

Use these tests on the actual ESP32-S3 board and Windows PC before relying on
remote wake while away. They are a manual acceptance procedure, not a claim
that hardware tests have already been performed.

Record the board model/revision, USB cable and PC port, power supply, firmware
commit, Windows version, motherboard/firmware version, MQTT broker, and the
sleep states reported by `powercfg /a`. Keep credentials out of test reports.

## 1. Build, flash, and enumeration

1. Install dependencies with `pio pkg install -e esp32-s3`, then run
   `python3 scripts/embed_web.py --check` and `python3 scripts/test_native.py`
   on a host with Python 3 and a C++ compiler. Run
   `node --test tests/test_portal.cjs` with Node.js.
2. Run `pio run -e esp32-s3` and confirm the build succeeds.
3. Flash using the board's UART connector. Open the 115200-baud UART monitor and
   reset the board.
4. Confirm the device ID and setup network information are printed.
5. Connect the native USB port to an awake Windows PC with a data cable.
6. Confirm a corresponding HID keyboard appears in Device Manager. Disconnect
   the native USB cable to identify the device when several keyboards exist.

**Pass:** firmware starts without a reset loop, settings access works, and the
native USB connection enumerates as a keyboard. UART logs remain separate from
the HID interface.

## 2. First-run configuration and saved settings

1. Start from factory-reset settings. Confirm `ESP32_Config` is an open network
   and join it without a Wi-Fi password.
2. Open `http://192.168.4.1/` and confirm the configuration page loads without a
   login or device key.
3. Enter a valid home Wi-Fi network, a separate device Wi-Fi password of 8–63
   printable ASCII characters, an MQTT TLS broker, username/password, its root
   CA certificate, and the default SHIFT / 100 ms key settings. Save.
4. Confirm connection to the chosen home Wi-Fi and that `ESP32_Config` stays
   visible. Confirm it rejects an incorrect device Wi-Fi password.
5. Join `ESP32_Config` with the chosen device Wi-Fi password and reopen
   `http://192.168.4.1/`. Confirm it loads without a page login and shows the
   intended settings. The station IP printed in the UART log must also work.
6. Disconnect **all** power to the board for several seconds, then reconnect it.
7. Confirm automatic home Wi-Fi and MQTT reconnection without re-entering
   settings, and confirm `ESP32_Config` still accepts the saved device password.
8. Confirm the device ID and topic prefix remain stable.

When upgrading from firmware that stored a device key, confirm the existing
Wi-Fi/MQTT configuration survives and the page opens without requesting that key.
Upgrade a saved schema-1 configuration without a device Wi-Fi password. Confirm
it still loads and its setup network is open; the next save must require a
device Wi-Fi password without discarding the other saved settings.

**Pass:** configuration survives complete loss of power, saved passwords are not
returned in page/API data, and the protected AP stays available after home Wi-Fi connects.

### Wi-Fi network picker

1. Open setup both through `ESP32_Config` and through the board's LAN IP.
   Confirm an automatic scan finishes and lists nearby 2.4 GHz networks,
   strongest first, with signal and open/password indicators. Multiple access
   points sharing an SSID should appear only once.
2. Select a protected network. Confirm its name appears in the picker, the
   redundant name field is hidden, and its password can be entered. Refresh
   the scan and confirm the selection and unsaved entries remain unchanged.
   Verify a saved network remains selectable even when absent from scan results.
   Save, reboot, and confirm connection to that network.
3. Select an open test network. Confirm **No password needed** replaces the
   password field. Save and verify the board connects. Then choose a protected
   network and confirm password entry returns.
4. Choose **Enter network manually…**, type a hidden network's SSID, and verify
   it can be saved and joined. Confirm manual entry is accessible while scanning,
   after an empty result, and after an error. Check a network name containing
   spaces, non-ASCII text, and HTML-like
   characters; names must display literally and retain their exact value.
5. Scan with the saved router unavailable and during station reconnect attempts.
   Verify scans finish or show a retryable error, the portal remains usable,
   and station retries resume after scanning. Return the router to service and
   confirm automatic reconnection.
6. Refresh repeatedly, exercise an empty/error result where possible, and save
   or reboot while a scan is pending. Confirm no stuck scanning indicator or
   unbounded scan-result memory growth over repeated scans. Check USB wake
   press/release timing during a scan and confirm no stuck key.

**Pass:** scanned and manually entered networks both work, scanning preserves
form entries, and the setup AP, reconnection, and USB wake remain usable.

## 3. Missing and interrupted Wi-Fi

| Case | Action | Expected result |
| --- | --- | --- |
| Saved network unavailable at boot | Temporarily switch off the configured router or boot out of its range. | `ESP32_Config` is available immediately after boot using its saved password. |
| Incorrect password | Save a deliberately incorrect home-network password. | The board remains recoverable through its setup AP; it does not loop through endless reboots. |
| Network returns | Restore the configured access point without resetting the ESP32. | The ESP32 reconnects automatically and reconnects MQTT; its setup AP remains visible. |
| Network lost after normal operation | Turn off the home access point after a successful connection. | The setup AP remains available with its saved password. |
| Broker-only outage | Keep Wi-Fi running but stop the broker. | Wi-Fi remains connected, and both the setup AP and LAN settings page remain reachable. |

During each case, join `ESP32_Config` with its device Wi-Fi password and use
the configuration page at `http://192.168.4.1/` during repeated station retries.
AP+STA share a Wi-Fi channel; a channel transition may require
reconnecting the setup client, but the board must remain recoverable.

## 4. Configuration validation and credential changes

Try an invalid broker port, a topic containing MQTT wildcards, an unsupported
key, and a key hold duration outside 20–500 ms. Confirm each invalid update is
rejected without replacing the previously working configuration.

Reopen a saved configuration. Change only a nonsecret field, leaving password
inputs blank, then save and reboot. Confirm the existing home Wi-Fi, device
Wi-Fi, and broker credentials still work. Separately test each explicit clear-password control
against a test network/broker where an empty password is valid. Confirm the
change takes effect and is not interpreted as “keep the old password.”

For the device Wi-Fi password, test 8- and 63-character values. Reject 1–7
characters, 64 characters, control characters, and non-ASCII characters without
changing saved settings. Confirm the first save rejects an empty device
password. After a password change, reconnect with the new password (forget the
saved network if needed), confirm the old password fails, and confirm the
home-network password was not changed. Verify API responses include only the
`apPasswordSet` indicator, not the device password.

Confirm `GET /api/config` and `GET /api/status` work without authentication.
Send a POST request with a missing or incorrect `X-CSRF-Token`; confirm HTTP 403
and no action. Use the current `csrfToken` returned by either GET endpoint to
confirm valid requests still work. After a reboot, confirm the previous token
is rejected and reloading the web page restores normal operation.

## 5. MQTT connection and command handling

Subscribe to the board's `/status` and `/result` topics using a separate client.
Do not treat `online` as evidence that the PC is awake; it describes the ESP32.

| Test | Expected result |
| --- | --- |
| Successful MQTT connection | Retained `/status` becomes `online`. |
| Remove ESP32 power | Broker eventually publishes retained `offline` through LWT, after its disconnection/keepalive detection. |
| Restart broker | Board reconnects automatically when the broker is available again. |
| Wrong broker password | Authentication fails; the device stays usable through the local portal. |
| Wrong CA or hostname | TLS verification fails; no insecure fallback occurs. |
| No usable time source at fresh boot | TLS waits/fails instead of bypassing certificate time checks. |
| Publish exact `wake`, QoS 0, retain off | One accepted wake action occurs. |
| Publish `WAKE`, `wake` plus newline, empty payload, or arbitrary text | No key press. |
| Publish to another board's command topic | No key press. |
| Send two valid commands less than 5 seconds apart | The second command does not create an additional key press. |
| Send a new valid command after the cooldown | A new wake action is accepted. |

### Retained-command test

1. Disconnect the ESP32 from the broker while leaving the test broker running.
2. Publish a retained `wake` to the board's command topic.
3. Reconnect or reboot the ESP32.
4. Verify that the retained subscription delivery does **not** trigger a key
   press.
5. Delete the retained message by publishing a zero-length retained payload.

MQTT 3.1.1 does not preserve the publication's RETAIN flag for every live
subscriber delivery. Do not test safe operation by sending retained commands to
an already-connected board: use a publisher configured with retain **off**.
The firmware's rejection prevents stored commands replayed during subscription;
it is not a general proof that every live retained publication can be detected.

Use QoS 0 for the command publisher; the board also subscribes at QoS 0. There
is no request-ID deduplication. A repeated valid application publish after the
cooldown can trigger another press, even if its sender considers it a retry.

## 6. Key press on an awake host

1. Leave Windows awake, select SHIFT with a 100 ms hold, and publish one wake
   command.
2. Confirm a single press and release with a keyboard-event viewer or equivalent
   local observation. SHIFT should not insert a text character.
3. Verify modifier state returns to normal; subsequent typing must not remain
   shifted.
4. Check the other configured key options in a controlled test application.
   SPACE and ENTER have visible effects, so use a disposable text window.
5. Test the minimum and maximum hold values, 20 ms and 500 ms.
6. Disconnect the native USB cable, leave the ESP32 independently powered, and
   publish a request. Confirm the result does not falsely claim Windows woke.
7. Reconnect USB and repeat after the cooldown; the device should recover.

**Pass:** key delivery and release behave as configured, and loss of USB is
reported as a USB-side problem rather than a confirmed PC wake.

## 7. Sleep wake

1. Identify the ESP32 HID keyboard in Windows. Inspect:

   ```powershell
   powercfg /a
   powercfg /devicequery wake_programmable
   powercfg /devicequery wake_armed
   ```

2. If supported but not armed, use the exact listed device name:

   ```powershell
   powercfg /deviceenablewake "HID Keyboard Device"
   ```

3. Put Windows into Sleep using the normal power menu. Wait until the transition
   completes.
4. Confirm the board remains powered and reachable through MQTT. Check whether
   its USB state reports suspend and whether the host enabled remote wake.
5. Publish one nonretained `wake`. Confirm the PC resumes, then verify the
   modifier key was released.
6. Inspect `powercfg /lastwake` and verify your remote desktop software is
   reachable after resume.

**Pass:** the actual machine resumes from its supported sleep state, the ESP32
stays online, and normal keyboard input is restored.

If the host does not arm USB remote wake, the ESP32 cannot enable host support by
itself. Record this as a host/configuration limitation, not an MQTT delivery
failure.

## 8. Explicit hibernation wake

Repeat the sleep test using the Windows **Hibernate** command. Confirm that
hibernation is available with `powercfg /a`; enable it as administrator if
appropriate with `powercfg /hibernate on`.

Verify independently that:

- The ESP32 still receives MQTT while the PC is hibernating.
- The USB path remains capable of accepting remote wake.
- The PC resumes from hibernation after the command.
- The configured key is released and remote desktop becomes reachable.

A PC that wakes from sleep may still lack USB wake from S4. Test and record S4
explicitly; ordinary shutdown, Fast Startup, and a completely unpowered PC are
different states. The acceptance result must name the state actually tested.

## 9. Factory reset

1. With firmware already running, hold BOOT continuously for 10 seconds.
2. Keep it held briefly after the clear-settings log appears; confirm firmware
   waits without restarting. Release BOOT and observe the reboot/setup behavior.
3. Confirm saved home Wi-Fi, device Wi-Fi password, and MQTT settings are erased.
4. Confirm `ESP32_Config` accepts connections without a Wi-Fi password again.
   Open the portal without a login or device key and complete provisioning.

Do not hold BOOT while pressing RESET for this test; that combination selects
the ESP32 download bootloader.

## Acceptance record

| Item | Result / notes |
| --- | --- |
| Board revision and power wiring | |
| Firmware commit and build result | |
| Windows version and firmware version | |
| USB host port and cable | |
| First setup / persistence | |
| Persistent setup AP / password / Wi-Fi recovery | |
| MQTT authentication / TLS / reconnect | |
| Retained command rejection / cooldown | |
| Key delivery and release | |
| Sleep state tested and result | |
| Hibernate state tested and result | |
| Remote desktop reachable after resume | |
| Factory reset | |

Keep UART logs and broker observations alongside this record, with credentials
removed. State any remaining untested hardware behavior before
deploying the device unattended.
