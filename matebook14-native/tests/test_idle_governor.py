"""FLMH idle windows, native powermetrics formats and read-only defaults."""
from copy import deepcopy
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import plistlib
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/perf-suite"))
import idle_governor as gov
from idle_policy import wake_rates
from idle_powermetrics import parse_powermetrics


def sample(end=False):
    # Synthetic 2 s, 3 GHz TSC. Use different fresh siblings at the two
    # endpoints, including a stale observation on one logical CPU.
    t = 2000 if end else 0
    n = 1 if end else 0
    return {
        gov.BOOT: "same-session",
        gov.TSC: "3000000000",
        gov.IDLE: (
            f"uptime_ms={10000 + t} pc2=4901173914 pc3=0 pc6=0 pc8=0 pc10=0 hwp_on=1 epoch=2\n"
            "boot[0]=ms:850:pc2=0:on=0:resc=0 boot[1]=ms:15851:pc2=123:on=0:resc=0:d=123\n"
            f"c0:0/{1 + 9000000*n}@{200 if end else 0}ms c13:0/{1 + 9000000*n}@{0 if end else 250}ms "
            f"c1:{n*4500000000}/0@50ms c9:0/0@1234ms c10:0/0@25ms "
            f"c11:0/{n*3000000000}@300ms c14:0/{n*3000000000}@30ms"
        ),
        gov.CST: "cpu=9 e2=0x74008008(lim=8 lock=1 c3d=0 c1d=1 c3u=0 c1u=1) pc2=99 pc7=0 pc9=0",
        gov.GPU: (f"up=1 suspended=0 fw_gt=0 fw_media=0 fw_gtonly=0 rc6_raw={hex(n*1403125)} "
                  f"mc6_raw={hex(n*1562500)} rc6=0 mc6=0 rc6_valid=1 mc6_valid=1"),
        gov.SMC: "vsmc=1 p_pkg=12500mW p_pkg_state=valid p_pkg_age_ms=20",
    }


TEXT = """*** Sampled system activity (2000ms elapsed) ***
*** Running tasks ***
Name                             ID     CPU ms/s  User%  Deadlines (<2 ms, 2-5 ms)  Wakeups (Intr, Pkg idle)
sync helper                      2004   95.30     15.0   501.2  31.2                1050.0  20.0
WindowServer                     82     200.00    81.4   15.0   3.4                 555.6   11.0
*** CPU Interrupt distribution ***
CPU 0:
Vector 0xdd(TMR): 1000.0 interrupts/sec
Vector 0xde(IPI): 1032.0 interrupts/sec
CPU 1:
Vector 0xdd(TMR): 1201.0 interrupts/sec
**** Processor usage ****
Intel energy model derived package power (CPUs+GT+SA): 14.23W
Package 0 C-state residency: 0.00% (C2: 0.00% C3: 0.00% C6: 0.00% C10: 0.00%)
Core 0 C-state residency: 85.00% (C3: 2.00% C6: 1.00% C7: 0.15%)
"""


class IdleWindows(unittest.TestCase):
    def setUp(self):
        self.a, self.b = gov.snapshot(sample()), gov.snapshot(sample(True))

    def test_raw_not_boot_or_gauge(self):
        self.assertEqual(self.a["cpu"]["pkg"]["pc2"], 4901173914)
        r = gov.analyze(self.a, self.b, [12, 13], metrics=parse_powermetrics(TEXT))
        self.assertEqual(r["pc_pct"], dict.fromkeys(gov.PC, 0.0))
        self.assertEqual(r["p_cc7_pct"], {"0/13": .15, "9/10": 0, "11/12": 50, "14/15": 50})
        self.assertEqual(r["starved_p_cores"], ["0/13", "9/10"])
        self.assertEqual(r["e_cc6_pct"]["1"], 75.0)
        self.assertEqual(r["gpu_pct"], {"rc6": 89.8, "mc6": 100.0})
        self.assertEqual(r["package_w"], 12.5)
        for finding in ("package-stalled", "gt-mostly-idle", "p-core-cc7-below-1pct",
                        "c1-auto-demotion-enabled", "saved-sub-2ms-timers"):
            self.assertIn(finding, r["findings"])

    def test_missing_reset_and_stale(self):
        self.b["cpu"]["pkg"]["pc2"] = 0
        self.b["cpu"]["cores"][13]["age_ms"] = 1000
        self.b["cpu"]["cores"][0] = None
        self.b["gpu"]["counters"]["mc6"] = None
        r = gov.analyze(self.a, self.b)
        self.assertIsNone(r["pc_pct"]["pc2"])
        self.assertIsNone(r["p_cc7_pct"]["0/13"])
        self.assertIsNone(r["gpu_pct"]["mc6"])
        self.assertIsNone(r["package_w"])
        self.assertNotIn("package-stalled", r["findings"])
        self.assertNotIn("gt-mostly-idle", r["findings"])
        self.assertIn("missing-or-stale-p-core", r["findings"])
        self.assertIsNone(gov.integer(str(2**64 - 1)))
        self.assertIsNone(gov.integer("na"))
        self.assertIsNone(gov.parse_gpu("up=1 suspended=1 rc6_valid=1 rc6_raw=7")["counters"]["rc6"])

    def test_wake_tsc_and_real_progress(self):
        for key in ("boot",):
            with self.assertRaises(ValueError):
                gov.analyze(self.a, dict(self.b, **{key: "new"}))
        for epoch in (3, 4, None):
            copy = deepcopy(self.b)
            copy["cpu"]["epoch"] = epoch
            with self.assertRaises(ValueError):
                gov.analyze(self.a, copy)
        self.b["cpu"]["pkg"]["pc2"] += 1
        self.assertIn("pc2-only", gov.analyze(self.a, self.b)["findings"])
        self.b["cpu"]["pkg"]["pc10"] = 600000000
        r = gov.analyze(self.a, self.b)
        self.assertEqual(r["pc_pct"]["pc10"], 10)
        self.assertNotIn("pc2-only", r["findings"])
        self.b["tsc"] = None
        self.assertIsNone(gov.analyze(self.a, self.b)["pc_pct"]["pc10"])

    def test_gpu_wrap_and_forcewake(self):
        self.a["gpu"]["counters"]["rc6"] = 2**32 - 500000
        self.b["gpu"]["counters"]["rc6"] = 1000000
        self.b["gpu"]["forcewake"]["fw_media"] = 1
        r = gov.analyze(self.a, self.b)
        self.assertEqual(r["gpu_pct"]["rc6"], 96)
        self.assertIn("forcewake-observed", r["findings"])
        self.assertNotIn("gt-mostly-idle", r["findings"])
        self.assertIsNone(gov.percent(9999999, 2, 1000, 1 << 32))

    def test_smcs_and_unprivileged_wake_rates(self):
        a = {(42, 1, "Agent"): (10, 2), (90, 1, "Reused"): (10, 9)}
        b = {(42, 1, "Agent"): (410, 12), (90, 2, "Reused"): (5000, 300)}
        self.assertEqual(wake_rates(a, b, 2), [dict(pid=42, name="Agent", intr_s=200, pkg_s=5)])
        clock = [0]
        class API:
            def wakeups(self):
                return a if not clock[0] else b
        def reader(names=None):
            raw = sample(clock[0] > 0)
            if clock[0] == 2:  # same cached reading as at 1 second
                raw[gov.SMC] = raw[gov.SMC].replace("age_ms=20", "age_ms=1020")
            return raw
        report = gov.sample_window(API(), 2, reader=reader, clock=lambda: clock[0],
                                   wait=lambda d: clock.__setitem__(0, clock[0]+d))
        self.assertEqual(report["watt_samples"], 1)
        self.assertEqual(report["package_w"], 12.5)
        self.assertEqual(report["wakeups"][0]["intr_s"], 200)

    def test_measure_control_and_incomplete(self):
        a = gov.analyze(self.a, self.b, [15])
        b = deepcopy(a)
        b["p_cc7_pct"]["0/13"] = 20.15
        b["pc_pct"]["pc2"] = 12.25
        b["package_w"] = 9.5
        samples = iter((a, b))
        result = gov.measure(None, 2, 0, sampler=lambda *_: next(samples))
        self.assertEqual(result["mode"], "control")
        delta = result["b_minus_a"]
        self.assertEqual(delta["package_w"], -5.5)
        self.assertEqual(delta["p_cc7_mean_pp"], 5.0)
        self.assertEqual(delta["pc_pp"]["pc2"], 12.25)
        self.assertTrue(delta["complete"])
        b["p_cc7_pct"]["0/13"] = None
        self.assertFalse(gov.compare(a, b)["complete"])
        self.assertEqual(gov.compare(a, b)["p_cc7_mean_pp"], 0)

    def test_default_is_read_only(self):
        with patch.object(gov, "Darwin"), patch.object(gov, "Policy") as policy, \
             patch.object(gov, "sample_window", return_value={}) as sample_window, \
             patch.object(gov.subprocess, "run") as run, redirect_stdout(io.StringIO()):
            self.assertEqual(gov.main(["--json"]), 0)
            sample_window.assert_called_once()
            policy.assert_not_called()
            run.assert_not_called()
        with self.assertRaises(ValueError):
            gov.read_nodes(["debug.flmhpm.on=0"])

    def test_partial_sysctl_multiline(self):
        text = "\n".join(f"{k}: {v}" for k, v in sample().items() if k != gov.SMC)
        with patch.object(gov.subprocess, "run") as run:
            run.return_value.stdout = text
            raw = gov.read_nodes()
            self.assertEqual(raw[gov.IDLE], sample()[gov.IDLE])
            self.assertEqual(gov.snapshot(raw)["missing"], [gov.SMC])
            self.assertEqual(run.call_args.args[0][0], "/usr/sbin/sysctl")


class SavedPower(unittest.TestCase):
    def test_tahoe_text(self):
        pm = parse_powermetrics(TEXT)
        self.assertEqual(pm["tasks"][0]["short_s"], 501.2)
        self.assertEqual(pm["tasks"][0]["name"], "sync helper")
        self.assertEqual(pm["tasks"][0]["pkg_s"], 20)
        self.assertEqual(pm["interrupts_s"], {"tmr": 2201, "ipi": 1032})
        self.assertEqual(pm["cpu_interrupts_s"]["0"], {"tmr": 1000, "ipi": 1032})
        self.assertEqual(pm["cpu_interrupts_s"]["1"], {"tmr": 1201})
        self.assertEqual(pm["package_w"], 14.23)
        self.assertEqual(pm["pc_pct"]["pc10"], 0)
        self.assertEqual(pm["cc7_pct"]["0"], .15)

    def test_qos_tiers(self):
        sample = TEXT.replace("Pkg idle)", "Pkg idle)  QOS (ms/s) Disabled Maint BG Util Default U-Init U-Intr")
        sample = sample.replace("1050.0  20.0", "1050.0  20.0  0 0 0 0 10.2 12.3 8")
        pm = parse_powermetrics(sample)
        self.assertEqual(pm["tasks"][0]["foreground_ms_s"], 20.3)
        self.assertEqual(pm["foreground_timer_pids"], [2004])

    def test_latest_not_sum_and_summary_columns(self):
        summary = """*** Sampled system activity (2000ms elapsed) ***
Name  ID CPU ms/s samp ms/s [total] User% Deadlines/s [total] (<2 ms, 2-5 ms) Wakeups/s [total] (Intr, Pkg idle) Dead
worker 444 3.21 2.72 [1.2] 42.9 12.3 [25] 4.2 [9] 32.6 [65] 9.1 [18]
**** Processor usage ****
Package Power: 7250 mW"""
        p = parse_powermetrics(TEXT + summary)
        self.assertEqual(p["samples"], 2)
        self.assertEqual(p["package_w"], 7.25)
        self.assertEqual(p["tasks"][0]["short_s"], 12.3)
        self.assertEqual(p["tasks"][0]["intr_s"], 32.6)

    def test_plist_stream(self):
        p = dict(tasks=[
            dict(name="sync", pid=88, timer_wakeups=[dict(interval_ns=2000000, wakeups_per_s=14.0)],
                 intr_wakeups_per_s=123, idle_wakeups_per_s=9,
                 qos_user_initiated_ms_per_s=34, qos_user_interactive_ms_per_s=2),
            dict(name="gone", pid=42, is_dead=True)],
            interrupts=[dict(cpu=0, vectors=[dict(name="TMR", events_per_s=23.0)])],
            processor=dict(package_watts=12.2, packages=[dict(package=0,
                c_states=[dict(name="C2", used_ratio=.213)],
                cores=[dict(core=0, c_states=[dict(name="C7", used_ratio=.02)])])]))
        stream = plistlib.dumps(dict(processor=dict(package_watts=18))) + b"\0" + plistlib.dumps(p) + b"\0"
        m = parse_powermetrics(stream)
        self.assertEqual(m["samples"], 2)
        self.assertEqual(m["package_w"], 12.2)
        self.assertEqual(len(m["tasks"]), 1)
        self.assertEqual(m["tasks"][0]["foreground_ms_s"], 36)
        self.assertEqual(m["tasks"][0]["short_s"], 14)
        self.assertEqual(m["interrupts_s"], {"tmr": 23})
        self.assertEqual(m["pc_pct"], {"pc2": 21.3})
        self.assertEqual(m["cc7_pct"], {"0": 2.0})
        binary = plistlib.dumps(p, fmt=plistlib.FMT_BINARY)
        self.assertEqual(parse_powermetrics(binary)["tasks"], m["tasks"])

    def test_offline_cli_and_invalid(self):
        for bad in ("", "not available", "<?xml garbage", plistlib.dumps({"invalid": True})):
            with self.assertRaises(ValueError):
                parse_powermetrics(bad)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "saved.txt"
            path.write_text(TEXT)
            output = io.StringIO()
            with patch.object(gov, "Darwin") as api, redirect_stdout(output):
                self.assertEqual(gov.main(["--offline", "--powermetrics", str(path), "--json"]), 0)
                api.assert_not_called()
            self.assertEqual(json.loads(output.getvalue())["package_w"], 14.23)


if __name__ == "__main__":
    unittest.main()
