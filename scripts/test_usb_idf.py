#!/usr/bin/env python3
"""Run native USB behavior tests; does not emulate hardware or the USB PHY."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SCENARIOS = (
    "startup", "raw_state", "unarmed", "resume_success", "resume_timeout",
    "wake_rejected", "all_keys", "endpoint_timeout", "failed_press",
    "release_pending", "late_completion", "synchronous_completion", "rollover",
    "hid_control", "restart_pending_release", "stale_suspend_timestamp",
)


def main():
    with tempfile.TemporaryDirectory(prefix="wakepc-usb-idf-") as temp:
        binary = Path(temp) / "test_usb_idf"
        command = [
            os.environ.get("CXX", "g++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "tests/usb_idf_stubs"),
            "-I" + str(ROOT / "main/include"),
            str(ROOT / "main/usb_wake.cpp"),
            str(ROOT / "main/wake_core.cpp"),
            str(ROOT / "tests/usb_idf_stubs/fake_usb_idf.cpp"),
            str(ROOT / "tests/usb_idf_test.cpp"), "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        for scenario in SCENARIOS:
            subprocess.run([str(binary), scenario], check=True)


if __name__ == "__main__":
    main()
