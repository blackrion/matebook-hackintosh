# SPDX-License-Identifier: MIT
from copy import deepcopy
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
        self.after.update(started=cycle["wake_at"]+1, last_cycle=cycle)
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

    def test_gpu(self):
        for key in bench.base.REQUIRED_COUNTERS:
            for sample in (self.before, self.after):
                with patch.dict(sample["gpu"], {key: 1}):
                    self.assertEqual(self.report()["status"], "FAIL")
