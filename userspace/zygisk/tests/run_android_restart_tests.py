#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run with unshare -Ur python3 userspace/zygisk/tests/run_android_restart_tests.py."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
if os.geteuid() != 0:
    raise SystemExit("Run in a root user namespace with unshare -Ur (or a disposable root container)")
with tempfile.TemporaryDirectory(prefix="yuki-restart-build-") as temporary:
    binary = str(Path(temporary) / "android_restart_test")
    subprocess.run([
        os.environ.get("CXX", "g++"), "-std=c++17", "-O1", "-g",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I" + str(root), "-I" + str(root / "kernel"),
        str(root / "userspace/zygisk/tests/android_restart_test.cpp"),
        str(root / "userspace/zygisk/daemon/catalog.cpp"), "-o", binary,
    ], check=True)
    subprocess.run([binary], check=True)
