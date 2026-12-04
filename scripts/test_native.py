#!/usr/bin/env python3
"""Compile core and actual USB state-machine tests without PlatformIO or an ESP32.

Uses CXX (default: c++) and optional CXXFLAGS, for example:
  CXXFLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' python3 scripts/test_native.py
All generated files are kept in a temporary directory and removed on exit.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def main() -> None:
    root = Path(__file__).resolve().parent.parent
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    extra_flags = shlex.split(os.environ.get("CXXFLAGS", ""))
    with tempfile.TemporaryDirectory(prefix="wake-pc-tests-") as temporary:
        suffix = ".exe" if os.name == "nt" else ""
        executable = Path(temporary) / ("wake_core_tests" + suffix)
        common = compiler + [
            "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
            "-I", str(root / "include"),
        ] + extra_flags
        command = common + [
            str(root / "src" / "wake_core.cpp"),
            str(root / "tests" / "test_core.cpp"),
            "-o", str(executable),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)

        usb_executable = Path(temporary) / ("wake_usb_tests" + suffix)
        usb_command = common + [
            "-I", str(root / "tests" / "usb_stubs"),
            "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DARDUINO_USB_MODE=0", "-DARDUINO_USB_CDC_ON_BOOT=0",
            str(root / "src" / "wake_core.cpp"),
            str(root / "src" / "usb_wake.cpp"),
            str(root / "tests" / "usb_stubs" / "fake_usb.cpp"),
            str(root / "tests" / "test_usb_wake.cpp"),
            "-o", str(usb_executable),
        ]
        subprocess.run(usb_command, check=True)
        for scenario in (
            "startup", "unarmed", "remote_rejected", "resume_success", "resume_timeout",
            "normal_keys", "not_ready", "press_failed", "release_pending", "rollover",
        ):
            subprocess.run([str(usb_executable), scenario], check=True)


if __name__ == "__main__":
    main()
