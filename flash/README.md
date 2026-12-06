# Prebuilt ESP32-S3 firmware

Built from the source included in this archive with ESP-IDF v5.5.6.
Target: ESP32-S3, DIO flash at 80 MHz, 4 MB configuration, no PSRAM required.
USB: native HID-only keyboard. Console: UART0 at 115200 baud.

Use these files only with an ESP32-S3 and at least 4 MB flash. For other board
settings, build the source with the appropriate menuconfig configuration.
The archive includes the resolved configuration as sdkconfig.build and hashes
of the artifacts in SHA256SUMS.txt in the project root.

## Flash without compiling

In PowerShell, change into this flash directory and run:

```powershell
python -m pip install "esptool==4.14.0"
python -m esptool --chip esp32s3 --port COM5 --baud 460800 --before default_reset --after hard_reset write_flash "@flash_args"
```

Replace COM5 with the actual programming port. If using an ESP-IDF terminal,
esptool is already installed and the pip command is unnecessary.

This command writes the bootloader, partition table and application separately:
- bootloader at 0x0
- partition table at 0x8000
- application at 0x10000

It preserves the original default NVS range (0x9000, size 0x5000), allowing the
schema-1 settings migration. Do not erase all flash if you want to keep settings.
A board using a different original partition layout needs separate migration.

For a single USB connector with no RESET button: unplug, hold BOOT while
reconnecting, release BOOT, then flash the new bootloader COM port. After flashing,
unplug/replug without holding BOOT if the firmware does not start automatically.
The application will appear as a keyboard; it has no native serial COM interface.
Use http://192.168.4.1 on ESP32_Config for configuration and USB diagnostics.

Software build and behavioral tests passed. Physical sleep/wake, Wi-Fi and broker
testing still requires your hardware; see ../docs/HARDWARE_TESTS.md.
