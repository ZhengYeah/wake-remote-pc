# ESP-IDF hardware acceptance procedure

Software tests/builds are recorded in BUILD_REPORT.md. The checks below need the
actual ESP32-S3, target PC, Wi-Fi and broker; they have not been performed here.
Record the board model, power source, USB port/cable, Windows build, output of
`powercfg /a`, and firmware version before testing.

## 1. Flash and preserve configuration

- Use ESP-IDF v5.5.6 and `idf.py -p COMx flash` (complete build, not app-only).
- Avoid `erase-flash` when migrating a board with the original default NVS layout.
- Confirm existing home Wi-Fi, AP password, MQTT settings and topic prefix remain.
- On a blank board, confirm ESP32_Config opens the portal at http://192.168.4.1.
- Save valid settings, then confirm the AP requires its new password after restart.
- Invalid settings or a storage error must not report a successful save or restart.
- Leave password fields blank to confirm old values remain; use explicit clear
  only when appropriate. Confirm GET config/status never return passwords.

## 2. Awake USB baseline

- Connect the **native USB data port** to the target PC, directly for initial tests.
- Identify **Wake Remote PC Keyboard (ESP-IDF)** in Windows by unplug/replug.
- Open the portal from a second device; expand USB sleep diagnostics.
- Confirm mounted=true, suspended=false and initialized=true.
- Send one test wake. Expect `key_sent` and no repeated keys/stuck modifier.
- Check configured keys individually in a harmless application if needed. SHIFT
  is the default because it does not type a character.
- Disconnect native USB while leaving the MCU powered: mounted becomes false,
  unmountCount rises, and wake requests return `usb_not_mounted` without a key.

## 3. Sleep and wake

1. Confirm an ordinary keyboard wakes the PC on the same port.
2. Check `powercfg /devicequery wake_armed` and `wake_programmable` for the ESP32
   device; enable its wake permission if available. It may be a new Windows
   device instance after switching from the Arduino descriptor.
3. Put Windows to sleep and observe the ESP32 from a phone/other computer.
4. Capture GET /api/status before sleep, while asleep and after a wake attempt.
   Record flat USB states, nested USB event counters and uptime.
5. A normal suspended/armed path is mounted=true, suspended=true,
   remoteWakeEnabled=true. Publish one exact `wake`, Retain off, QoS0. Allow
   up to 30 seconds for the PC to wake.
6. Confirm resumeCount increases, USB resumes, both reports complete, and the PC
   actually wakes. Then check RDP separately.
7. Repeat at least five sleep/resume cycles and one longer sleep period.
8. Test explicit hibernation separately; sleep success does not establish S4 wake.

If uptime continues but unmountCount rises, the MCU remained running while the
USB stack saw a disconnect. Keep that evidence; do not remove the mounted/armed
checks to force a wake signal. Compare a direct port, host power management and
board VBUS/power design. If uptime restarts, investigate power/reset first.

## 4. Report-release recovery

- During a wake sequence, unplug the USB data connection while maintaining MCU
  power, then reconnect. Use a harmless test program.
- An unconfirmed release should produce `release_pending`; new presses remain
  blocked until an all-keys-up transfer completes.
- Verify the modifier/key is not stuck after reconnection.
- A timed-out command must never be retried as another key-down on its own.
- Open a slow HTTP request or run a Wi-Fi scan while sending a key. Network work
  must not extend the configured key hold; verify this with a USB trace if timing
  is important to your host/application.

## 5. MQTT and network recovery

- Subscribe to `/status` and `/result`; wait for retained `online`.
- Correct command: four bytes `wake`; test newline, JSON, uppercase and empty
  payloads are rejected/ignored without USB input.
- Set a retained `wake` while the ESP32 is disconnected, then reconnect. The
  replay on subscription must be rejected. Remove the retained command afterwards.
  Always use Retain off for real commands; MQTT3.1.1 live forwards can clear the flag.
- Send rapid commands: at most one accepted command per 30 seconds, with no
  delayed burst when the PC or MQTT connection returns.
- Turn off the broker and Wi-Fi separately. The AP must stay usable; after service
  returns, Wi-Fi/MQTT reconnect. There must be no stale wake queued from offline time.
- Wrong TLS CA/hostname or invalid clock must prevent MQTT TLS connection. A
  correct CA and available SNTP should restore connection without disabling checks.
- Revoke subscription permissions; the device must not announce online merely
  because CONNECT succeeded. Restore permissions and verify recovery.
- Scan nearby Wi-Fi while connected; preserve the working station connection and
  unsaved form edits. Dense/empty/hidden-network cases should remain usable.

## 6. Reset, reboot and power

- Hold the configured BOOT/reset GPIO low ten seconds **while running**, then
  release. Only application settings should clear; the AP becomes open again.
- Reboot during a web request and a wake request. The API must reject new writes
  after restart is scheduled, and the coordinator should release a held key first.
- For a single USB connector, enter ROM download by holding BOOT during reconnect.
  No application COM port is expected from this HID-only build.
- Test the actual always-on power arrangement during the target sleep state.
  For self-powered mode, verify VBUS sensing and no back-power path against the
  board schematic. USB bus suspend current compliance is separate from whether
  a particular PC supplies enough standby power for an always-on Wi-Fi radio.
