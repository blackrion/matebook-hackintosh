# SPDX-License-Identifier: MIT
from copy import deepcopy
import json
import subprocess
import sys
import unittest
from unittest.mock import patch

from power import sleep_cycle_bench as bench, tsc_probe

LOG = """2026-12-23 22:55:53 +0800 Sleep    Entering Sleep state due to 'Clamshell Sleep'
2026-12-23 22:55:54 +0800 Wake Requests   Maintenance
2026-12-23 22:56:11 +0800 DarkWake   DarkWake from Deep Idle due to RTC
2026-12-23 22:56:28 +0800 Wake    Wake from Deep Idle [CDNVA] : due to LID/Lid Open Using BATT"""


class Clock(unittest.TestCase):
    def test_log(self):
        log = "kernel TSC Deadline Timer supported and enabled\nkernel startScan"
        self.assertEqual(tsc_probe.inspect_log(log), dict(kernel_tsc_lines=1, kernel_errors=[],
                                                         deadline_timer=True))
        for issue in ("TSC drift", "TSC out of sync", "unstable TSC", "TSC skew"):
            self.assertEqual(tsc_probe.inspect_log(log+"\n"+issue)["kernel_errors"], [issue])

    def test_direct_script_isolated(self):
        # No repository import path, Darwin clock or live log required.
        code = """
import ctypes, runpy, subprocess, sys
from unittest.mock import patch
class Clock:
    def __call__(self):
        return 42
class Library:
    mach_absolute_time = Clock()
with patch.object(ctypes, 'CDLL', return_value=Library()), patch.object(
        subprocess, 'check_output', return_value=b'kernel TSC drift'):
    runpy.run_path(sys.argv[1], run_name='__main__')
"""
        proc = subprocess.run([sys.executable, "-I", "-B", "-c", code, tsc_probe.__file__],
                              capture_output=True, text=True, timeout=20)
        self.assertEqual(proc.returncode, 1, proc.stderr)
        self.assertEqual(json.loads(proc.stdout)["kernel_errors"], ["kernel TSC drift"])

    def test_bounded_log_timeout(self):
        with patch.object(tsc_probe, "absolute_clock", return_value=lambda: 1), \
                patch.object(subprocess, "check_output", side_effect=subprocess.TimeoutExpired("log", 5)) as log:
            result = tsc_probe.sample()
        args = log.call_args.args[0]
        self.assertEqual(args[args.index("--last")+1], "15m")
        self.assertEqual(log.call_args.kwargs["timeout"], 5)
        self.assertTrue(result["log_timeout"] and result["log_truncated"])
        self.assertIsNone(result["kernel_errors"])
        self.assertEqual(result["samples"], 320000)
        self.assertTrue(tsc_probe.monotonic_passed(result))
        self.assertFalse(tsc_probe.passed(result))
        result["regressions"] = 1
        self.assertFalse(tsc_probe.monotonic_passed(result))

    def test_regression(self):
        with patch.object(tsc_probe, "THREADS", 1), patch.object(tsc_probe, "ROUNDS", 4):
            self.assertEqual(tsc_probe.stress(iter([2, 2, 1, 4]).__next__), 1)


class Cycle(unittest.TestCase):
    def setUp(self):
        cycle = bench.last_cycle(LOG)
        self.before = dict(boot="a", finished=cycle["sleep_at"]-1, CpuTscSync=False,
                           tsc_monotonic=dict(threads=16, samples=320000, regressions=0,
                                              kernel_tsc_lines=1, kernel_errors=[]),
                           platform=dict(wake_count=3, pkg_temp_c=55, Fan0RPM=5000, Fan1RPM=5100,
                                         BatteryDeciKelvin=3055, BacklightRestoreFailed=False, HWPVerified=True),
                           touchpad=dict(retries=0, step="streaming", input_frames_failed=0, decode_fail_frames=0),
                           keyboard=dict(recoveries=0, unknown_scans=1),
                           gpu=dict.fromkeys(bench.base.REQUIRED_COUNTERS, 0))
        self.after = deepcopy(self.before)
        self.after.update(started=cycle["wake_at"]+1, last_cycle=cycle, display={})
        self.after["platform"]["wake_count"] += 1

    def report(self):
        return bench.compare(self.before, self.after)

    def test_success(self):
        self.after["touchpad"]["retries"] = 2
        self.after["keyboard"].update(recoveries=1, unknown_scans=4)
        report = self.report()
        self.assertEqual(report["status"], "PASS")
        self.assertEqual(report["delta"]["keyboard"], dict(recoveries=1, unknown_scans=3))
        self.assertEqual(report["delta"]["touchpad"]["retries"], 2)
        self.assertEqual(self.after["last_cycle"]["duration_seconds"], 35)
        self.assertEqual(self.after["last_cycle"]["reason"], "LID/Lid Open")

    def test_no_system_sleep(self):
        for log in ("", LOG.rsplit("\n", 1)[0], LOG.split("\n")[-1]):
            self.after["last_cycle"] = bench.last_cycle(log)
            self.assertEqual(self.report()["status"], "no_system_sleep_observed")

    def test_historical_cycle(self):
        self.before["finished"] = self.after["last_cycle"]["wake_at"]
        self.assertEqual(self.report()["status"], "no_system_sleep_observed")

    def test_platform(self):
        for key, value in (("BacklightRestoreFailed", True), ("HWPVerified", False), ("wake_count", 3)):
            with patch.dict(self.after["platform"], {key: value}):
                self.assertEqual(self.report()["status"], "FAIL")

    def test_touchpad(self):
        for key, value in (("step", "reset"), ("decode_fail_frames", 1), ("input_frames_failed", 1)):
            with patch.dict(self.after["touchpad"], {key: value}):
                self.assertEqual(self.report()["status"], "FAIL")

    def test_tsc(self):
        for key, value in (("CpuTscSync", True), ("boot", "b")):
            with patch.dict(self.after, {key: value}):
                self.assertEqual(self.report()["status"], "FAIL")
        self.after["tsc_monotonic"]["regressions"] = 1
        self.assertEqual(self.report()["status"], "FAIL")

    def test_cycle_with_limited_log(self):
        clock = self.after["tsc_monotonic"]
        clock.update(kernel_tsc_lines=0, log_truncated=True)
        self.assertEqual(self.report()["status"], "PASS")
        clock.update(kernel_errors=None, kernel_tsc_lines=None, log_timeout=True, log_error="timeout")
        self.assertEqual(self.report()["status"], "PASS")
        clock.update(kernel_errors=["TSC skew"])
        self.assertEqual(self.report()["status"], "FAIL")

    def test_gpu(self):
        for key in bench.base.REQUIRED_COUNTERS:
            for sample in (self.before, self.after):
                with patch.dict(sample["gpu"], {key: 1}):
                    self.assertEqual(self.report()["status"], "FAIL")

    def test_wake_evidence_unknown(self):
        result = self.report()
        self.assertTrue(result["wake"]["platform"]["passed"])
        self.assertTrue(result["wake"]["backlight"]["restored"])
        for group in ("touchpad", "keyboard"):
            self.assertIsNone(result["wake"][group]["passed"])

    def test_device_wake_counters(self):
        for group in ("touchpad", "keyboard"):
            with patch.dict(self.before[group], wake_count=5):
                for count in (4, 5, 6):
                    with patch.dict(self.after[group], wake_count=count):
                        result = self.report()
                        self.assertEqual(result["status"], "PASS" if count == 6 else "FAIL")
                        self.assertEqual(result["wake"][group]["delta"], count-5)

    def test_cross_window_clock(self):
        self.before["mach_ticks"] = 99
        for tick in (98, 99, None, 100):
            self.after["mach_ticks"] = tick
            self.assertEqual(self.report()["status"], "PASS" if tick == 100 else "FAIL")

    def test_no_cycle_has_no_restore_evidence(self):
        self.after["last_cycle"] = None
        self.assertIsNone(self.report()["wake"]["backlight"]["restored"])

    def test_cli_exit_codes(self):
        from contextlib import redirect_stdout, redirect_stderr
        import io
        import json
        for field, change, expected in (
                (None, {}, 0), (None, {"last_cycle": None}, 2),
                ("tsc_monotonic", {"regressions": 1}, 1),
                ("platform", {"BacklightRestoreFailed": True}, 1),
                ("gpu", {next(iter(self.after["gpu"])): 1}, 1)):
            out = io.StringIO()
            target = self.after[field] if field else self.after
            with self.subTest(change=change), patch.dict(target, change), \
                    patch.object(bench.sys, "argv", ["bench", "--diff", "before.json"]), \
                    patch.object(bench.Path, "read_text", return_value=json.dumps(self.before)), \
                    patch.object(bench, "collect", return_value=self.after), \
                    redirect_stdout(out), redirect_stderr(io.StringIO()):
                self.assertEqual(bench.main(), expected)
                self.assertEqual(json.loads(out.getvalue())["status"],
                                 ("PASS", "FAIL", "no_system_sleep_observed")[expected])
