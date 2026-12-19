# SPDX-License-Identifier: GPL-2.0
r"""Windows hardware acceptance tests; run from an elevated terminal.

Install PawnIO and build RyzenAdj first. Python 3 and a 64-bit build are required.
Set RYZENADJ_DIR to the directory containing ryzenadj.exe, libryzenadj.dll,
and RyzenSMU.bin. For example, in PowerShell:

    $env:RYZENADJ_DIR = (Resolve-Path .\build).Path
    python tests\windows_hardware.py -v

The default tests read telemetry and repeatedly initialize and clean up the DLL.
To test adjustment and readback, explicitly opt in:

    $env:RYZENADJ_TEST_ADJUST = '1'
    python tests\windows_hardware.py -v

This sets the temperature limit to 80 C, then attempts to restore the original
integer limit in a finally block. Restoration cannot be guaranteed after a crash,
forced termination, firmware intervention, or an I/O failure. Check the original
limit and do not run the adjustment test if restoring it would be unsafe.

To test the same DLL handle across sleep/resume, set RYZENADJ_TEST_RESUME=1.
The test pauses for you to put Windows to sleep and wake it. It cannot verify
that sleep actually happened. Repeat the tests with HWiNFO running to check for
observable conflicts; this script does not detect or control HWiNFO. Check
Windows driver state separately to confirm no legacy driver is loaded.
"""

import ctypes
import math
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest


WINDOWS = sys.platform == "win32"
BUILD_DIR = Path(os.environ.get("RYZENADJ_DIR", "build")).resolve()


def load_library():
    dll = ctypes.WinDLL(str(BUILD_DIR / "libryzenadj.dll"))
    dll.init_ryzenadj.restype = ctypes.c_void_p
    dll.cleanup_ryzenadj.argtypes = [ctypes.c_void_p]
    dll.init_table.argtypes = [ctypes.c_void_p]
    dll.init_table.restype = ctypes.c_int
    dll.refresh_table.argtypes = [ctypes.c_void_p]
    dll.refresh_table.restype = ctypes.c_int
    dll.get_table_ver.argtypes = [ctypes.c_void_p]
    dll.get_table_ver.restype = ctypes.c_uint32
    dll.get_tctl_temp.argtypes = [ctypes.c_void_p]
    dll.get_tctl_temp.restype = ctypes.c_float
    dll.get_tctl_temp_value.argtypes = [ctypes.c_void_p]
    dll.get_tctl_temp_value.restype = ctypes.c_float
    dll.set_tctl_temp.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    dll.set_tctl_temp.restype = ctypes.c_int
    return dll


@unittest.skipUnless(WINDOWS, "Windows and PawnIO hardware required")
class RyzenAdjHardwareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for name in ("ryzenadj.exe", "libryzenadj.dll", "RyzenSMU.bin"):
            if not (BUILD_DIR / name).is_file():
                raise RuntimeError(f"Missing {BUILD_DIR / name}; set RYZENADJ_DIR")
        cls.dll = load_library()

    def open_ryzenadj(self):
        handle = self.dll.init_ryzenadj()
        self.assertTrue(handle, "init_ryzenadj failed; check PawnIO and permissions")
        self.addCleanup(self.dll.cleanup_ryzenadj, handle)
        self.assertEqual(self.dll.init_table(handle), 0, "init_table failed")
        self.assertNotEqual(self.dll.get_table_ver(handle), 0)
        return handle

    def assert_telemetry(self, handle):
        self.assertEqual(self.dll.refresh_table(handle), 0, "refresh_table failed")
        limit = self.dll.get_tctl_temp(handle)
        temperature = self.dll.get_tctl_temp_value(handle)
        self.assertTrue(math.isfinite(limit) and 0 < limit <= 130, f"temperature limit: {limit}")
        self.assertTrue(math.isfinite(temperature) and 0 < temperature <= 130,
                        f"temperature: {temperature}")
        return limit

    def wait_for_limit(self, handle, expected):
        deadline = time.monotonic() + 5
        while True:
            actual = self.assert_telemetry(handle)
            if abs(actual - expected) <= 0.5:
                return
            if time.monotonic() >= deadline:
                self.fail(f"Expected temperature limit {expected}, got {actual}")
            time.sleep(0.5)

    def test_cli_info(self):
        result = subprocess.run([str(BUILD_DIR / "ryzenadj.exe"), "--info"],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PM Table Version:", result.stdout)
        self.assertIn("THM LIMIT CORE", result.stdout)
        self.assertIn("THM VALUE CORE", result.stdout)
        self.assertNotIn("Unable to refresh power metric table", result.stdout)
        self.assertNotIn("Unable to init power metric table", result.stdout)

    def test_repeated_initialization_polling_and_cleanup(self):
        for _ in range(3):
            handle = self.dll.init_ryzenadj()
            self.assertTrue(handle, "init_ryzenadj failed")
            try:
                self.assertEqual(self.dll.init_table(handle), 0)
                self.assertNotEqual(self.dll.get_table_ver(handle), 0)
                for _ in range(3):
                    self.assert_telemetry(handle)
                    time.sleep(0.1)
            finally:
                self.dll.cleanup_ryzenadj(handle)

    @unittest.skipUnless(os.environ.get("RYZENADJ_TEST_ADJUST") == "1",
                         "set RYZENADJ_TEST_ADJUST=1 to change the temperature limit")
    def test_cli_adjustment_and_dll_readback(self):
        handle = self.open_ryzenadj()
        original = self.assert_telemetry(handle)
        self.assertTrue(40 <= original <= 110 and original.is_integer(),
                        f"Cannot safely restore non-integer or unexpected limit: {original}")
        try:
            result = subprocess.run([str(BUILD_DIR / "ryzenadj.exe"), "--tctl-temp=80"],
                                    capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Successfully set tctl_temp to 80", result.stdout)
            self.wait_for_limit(handle, 80.0)
        finally:
            restored = self.dll.set_tctl_temp(handle, int(original))
            if restored != 0:
                self.fail(f"Failed to restore original temperature limit {original}: {restored}")
            self.wait_for_limit(handle, original)

    @unittest.skipUnless(os.environ.get("RYZENADJ_TEST_RESUME") == "1",
                         "set RYZENADJ_TEST_RESUME=1 for manual sleep/resume")
    def test_poll_after_manual_sleep_resume(self):
        handle = self.open_ryzenadj()
        self.assert_telemetry(handle)
        input("Put Windows to sleep, wake it, then press Enter to continue: ")
        for _ in range(3):
            self.assert_telemetry(handle)
            time.sleep(0.1)


if __name__ == "__main__":
    unittest.main()
