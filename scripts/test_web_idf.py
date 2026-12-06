#!/usr/bin/env python3
"""Test real HTTP route handlers with ESP-IDF transport/service stubs."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
idf = os.environ.get("IDF_PATH")
cjson = os.environ.get("CJSON_INCLUDE_DIR")
if not cjson and idf:
    cjson = str(Path(idf) / "components/json/cJSON")
if not cjson or not (Path(cjson) / "cJSON.c").is_file():
    raise SystemExit("Set IDF_PATH to ESP-IDF or CJSON_INCLUDE_DIR to cJSON.c/cJSON.h's directory.")

with tempfile.TemporaryDirectory(prefix="wakepc-http-") as directory:
    build = Path(directory)
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
        "-I", cjson, "-c", str(Path(cjson) / "cJSON.c"), "-o", str(build / "cjson.o"),
    ], check=True)
    subprocess.run([
        os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-pthread",
        "-I", str(ROOT / "tests/web_idf_stubs"), "-I", str(ROOT / "tests/config_idf_stubs"),
        "-I", str(ROOT / "main/include"), "-I", cjson,
        str(ROOT / "tests/test_web_idf.cpp"), str(ROOT / "main/web_server.cpp"),
        str(ROOT / "main/config_store.cpp"), str(ROOT / "main/wake_core.cpp"),
        str(build / "cjson.o"), "-o", str(build / "test_http"),
    ], check=True)
    subprocess.run([str(build / "test_http")], check=True)
