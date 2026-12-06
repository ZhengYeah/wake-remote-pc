#!/usr/bin/env python3
"""Run ESP-IDF port host regressions (C/C++ compiler and ESP-IDF required).

These tests substitute hardware/NVS I/O only; they do not establish physical USB
wake support. The browser flow tests are run separately using Node.js.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(command):
    subprocess.run(command, check=True, cwd=ROOT)


def main():
    with tempfile.TemporaryDirectory(prefix="wakepc-native-") as temporary:
        directory = Path(temporary)
        common = [os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                  "-I", str(ROOT / "main/include")]
        core = directory / "core-tests"
        run(common + [str(ROOT / "main/wake_core.cpp"), str(ROOT / "tests/test_core.cpp"), "-o", str(core)])
        run([str(core)])
        network = directory / "network-tests"
        run(common + [str(ROOT / "main/mqtt_command.cpp"), str(ROOT / "main/captive_dns.cpp"),
                      str(ROOT / "tests/network_protocol_test.cpp"), "-o", str(network)])
        run([str(network)])
    for suite in ("test_config_idf.py", "test_usb_idf.py", "test_web_idf.py"):
        run([sys.executable, str(ROOT / "scripts" / suite)])


if __name__ == "__main__":
    main()
