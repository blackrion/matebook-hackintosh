"""Offline unit tests for `./hacktion counters` parser, formatter, and diff."""
from argparse import Namespace
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "matebook14-native/tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

from hacktion_lib.counters import cmd_counters, diff_counters, format_compact, parse_counters


SAMPLE_SYSCTLS = {
    "debug.nmxaccel_vbl_due": "88307",
    "debug.nmxaccel_vbl_nophase": "0",
    "debug.nmxaccel_vbl_unknown": "0",
    "debug.nmxaccel_vbl_miss": "49764",
    "debug.nmxaccel_depth": "0",
    "debug.nmxaccel_present_window": (
        "mark n 256 p50 9884 p95 12030 p99 13551 max 14002 over_8333us 256 over_16667us 0"
    ),
    "debug.nmxaccel_producer_summary": "pending=1024 paired=1024 settled_after_deadline=912 max_settled_ready_ns=117592",
    "debug.nmxaccel_color_unhandled": "93336",
    "debug.nmxaccel_color_stats": "degamma=0 ctm=10 plane_gamma=93336 tx_bgra=93336",
    "debug.intelxefb_panel_snapshot": (
        "bpc=8 dither=0 plane10=0 fbc=0 dmc_ver=2.23 bpc10_active=0 bpc10_reason=vrr-active"
    ),
    "debug.intelxefb_psr_stats": "enabled=0 psr2_ready=1 reason=opt-in-disabled",
    "debug.intelxe.stats": (
        "user fences: execs 0; binds written 0\n"
        "rb8 cost: TLB round trips 10985 (mean 134 us, max 1193 us); EXECs to the worker for in-fences 16492\n"
        "waits: fallback wakeups 261117, completed by the fallback (missed interrupt) 190; raced 11098\n"
        "surface fences: attached 3387736, imported 3288779\n"
    ),
    "debug.intelxe.tlb_inring": "0",
    "debug.intelxe.bind_async": "0",
    "debug.intelxe.irq_wake": "0",
    "debug.flmhpm.cstate_info": (
        "cpu=9 e2=0x74008008(lim=8 lock=1) cc6=100 cc7=200 pc2=300 pc3=0 pc6=0 pc7=0 pc8=0 pc9=0 pc10=0"
    ),
    "debug.flmhpm.smc": (
        "pkg_temp=77 p_pkg=27601mW p_ia=13356mW p_gt=9358mW fan0=3840 fan1=3600 age_ms=32"
    ),
    "debug.flmhpm.calls": "4287580",
    "debug.flmhpm.rescaled": "1366591",
    "debug.hc_boost": "0",
    "debug.hc_stat": "bg E/P 515288/27045 | fg P/E 20499175/2408711",
}

SAMPLE_PMSET = "System-wide power settings:\n SleepDisabled\t\t1\n"
SAMPLE_WDUTIL = "Tx Rate : 1200.0 Mbps\nMCS Index : 11\nNSS : 1\nChannel : 5g44/160\n"


class CountersTest(unittest.TestCase):
    def test_phase_coverage_and_interval(self):
        raw = {
            "debug.nmxaccel_vbl_due": "70",
            "debug.nmxaccel_vbl_nophase": "25",
            "debug.nmxaccel_vbl_unknown": "5",
            "debug.nmxaccel_vbl_miss": "30",
            "debug.nmxaccel_present_deadline": (
                "version_fallback=0 reprobe=0 duration=n/sum_us/max_us\n"
                "first pending=10 ready=1 phase_miss=9 nophase_miss=0\n"
                "steady pending=60 ready=20 phase_miss=16 nophase_miss=4 expired=0"
            ),
        }
        before = parse_counters(raw)
        row = before["display_120hz"]
        for key, value in dict(vbl_total=100, vbl_checked=95, vbl_miss_pct=31.58, vbl_nophase_pct=25,
                               steady_pending=60, steady_ready=20, steady_phase_miss=16,
                               steady_nophase_miss=4, steady_phase_miss_pct=20,
                               steady_miss_pct=25).items():
            self.assertEqual(row[key], value)
        self.assertIn("vbl_miss=30/95 (31.58%, nophase=25.0%) unchecked=5", format_compact(before))
        raw.update({"debug.nmxaccel_vbl_due": "76", "debug.nmxaccel_vbl_miss": "32",
                    "debug.nmxaccel_vbl_nophase": "28", "debug.nmxaccel_vbl_unknown": "6",
                    "debug.nmxaccel_present_deadline":
                        "steady pending=66 ready=22 phase_miss=17 nophase_miss=5"})
        after = parse_counters(raw)
        delta = diff_counters(before, after)
        d = delta["display_120hz"]
        self.assertEqual(d["vbl_total"], 10)
        self.assertEqual(d["vbl_miss_pct"], 22.22)
        self.assertEqual(d["vbl_nophase_pct"], 30)
        self.assertEqual(d["steady_phase_miss_pct"], 12.5)
        self.assertEqual(d["steady_miss_pct"], 25)
        text = format_compact(after, delta)
        self.assertEqual(len(text.splitlines()), 6)
        self.assertIn("vbl_miss=2/9 (22.22%, nophase=30.0%) unchecked=1", text)
        self.assertIn("steady_phase_miss=1/8 (12.5%)", text)

    def test_window_skew_preserves_counts_and_suppresses_only_invalid_rates(self):
        def snapshot(due, miss):
            return parse_counters({"kern.bootsessionuuid": "same",
                "debug.nmxaccel_vbl_due": str(due), "debug.nmxaccel_vbl_miss": str(miss),
                "debug.nmxaccel_vbl_nophase": "0", "debug.nmxaccel_vbl_unknown": "0",
                "debug.nmxaccel_present_deadline":
                    f"steady pending={due} ready=0 phase_miss={miss} nophase_miss=0"})
        for count in (0, 1825, 100000):
            before, after = snapshot(2000, 1200), snapshot(2000+count, 1201+count)
            delta = diff_counters(before, after)
            row = delta["display_120hz"]
            self.assertEqual((row["vbl_miss"], row["vbl_checked"]), (count+1, count))
            self.assertCountEqual(row["counter_window_skew"],
                                  ["vbl_miss_pct", "steady_phase_miss_pct", "steady_miss_pct"])
            self.assertTrue(all(row[k] is None for k in row["counter_window_skew"]))
            self.assertIn(f"vbl_miss={count+1}/{count} (n/a", format_compact(after, delta))
        exact = diff_counters(snapshot(2000, 1200), snapshot(2001, 1201))["display_120hz"]
        self.assertEqual(exact["vbl_miss_pct"], 100)
        self.assertNotIn("counter_window_skew", exact)

    def test_zero_due_and_bucket_reset(self):
        raw = {"debug.nmxaccel_vbl_due": "0", "debug.nmxaccel_vbl_nophase": "4",
               "debug.nmxaccel_vbl_miss": "1"}
        before = parse_counters(raw)
        self.assertEqual(before["display_120hz"]["vbl_miss_pct"], 25)
        raw.update({"debug.nmxaccel_vbl_due": "20", "debug.nmxaccel_vbl_nophase": "1"})
        d = diff_counters(before, parse_counters(raw))["display_120hz"]
        self.assertEqual(d["vbl_total"], "reset")
        self.assertIsNone(d["vbl_miss_pct"])

    def test_legacy_snapshot_missing_coverage(self):
        due_only = parse_counters({"debug.nmxaccel_vbl_due": "10", "debug.nmxaccel_vbl_miss": "2"})
        self.assertIsNone(due_only["display_120hz"]["vbl_miss_pct"])
        old = {"display_120hz": {"vbl_due": 20, "vbl_miss": 3, "vbl_miss_pct": 15.0}}
        after = parse_counters({"debug.nmxaccel_vbl_due": "30", "debug.nmxaccel_vbl_miss": "5",
                                "debug.nmxaccel_vbl_nophase": "10",
                                "debug.nmxaccel_present_deadline":
                                    "first pending=7 ready=1 phase_miss=1 nophase_miss=0"})
        self.assertIsNone(after["display_120hz"]["steady_pending"])
        stdout = StringIO()
        with patch("pathlib.Path.read_text", return_value=json.dumps(old)), redirect_stdout(stdout), \
                patch("hacktion_lib.counters.collect_counters", return_value=after):
            self.assertEqual(cmd_counters(Namespace(diff="old.json", json=True)), 0)
        delta = json.loads(stdout.getvalue())["delta"]
        d = delta["display_120hz"]
        self.assertEqual(d["vbl_due"], 10)
        self.assertEqual(d["vbl_miss"], 2)
        for key in ("vbl_nophase", "vbl_unknown", "vbl_total", "vbl_miss_pct",
                    "vbl_nophase_pct", "steady_pending", "steady_miss_pct"):
            self.assertIsNone(d[key])
        self.assertEqual(len(format_compact(after, delta).splitlines()), 6)

    def test_parse_and_format(self):
        snap = parse_counters(SAMPLE_SYSCTLS, pmset_text=SAMPLE_PMSET, wdutil_text=SAMPLE_WDUTIL)
        self.assertEqual(snap["display_120hz"]["vbl_miss_pct"], 56.35)
        self.assertEqual(snap["display_120hz"]["depth"], 0)
        self.assertEqual(snap["color_panel"]["bpc10_reason"], "vrr-active")
        self.assertEqual(snap["color_panel"]["psr2_ready"], 1)
        self.assertEqual(snap["gpu_sync"]["fallback_wakeups"], 261117)
        self.assertEqual(snap["gpu_sync"]["missed_irq"], 190)
        self.assertFalse(snap["power_cstate"]["deep_pc_nonzero"])
        self.assertEqual(snap["sched_io"]["wifi_tx_mbps"], 1200.0)
        self.assertEqual(snap["sched_io"]["wifi_nss"], 1)
        text = format_compact(snap)
        self.assertEqual(len(text.splitlines()), 6)
        self.assertIn("pc3-10=0", text)

    def test_diff_cumulative(self):
        before = parse_counters(SAMPLE_SYSCTLS, pmset_text=SAMPLE_PMSET, wdutil_text=SAMPLE_WDUTIL)
        after_raw = dict(SAMPLE_SYSCTLS)
        after_raw["debug.nmxaccel_vbl_due"] = "88407"
        after_raw["debug.nmxaccel_vbl_miss"] = "49766"
        after_raw["debug.flmhpm.cstate_info"] = (
            "cpu=9 e2=0x74008008(lim=8 lock=1) cc6=150 cc7=250 pc2=310 pc3=50 pc6=10 pc7=0 pc8=0 pc9=0 pc10=0"
        )
        after = parse_counters(after_raw, pmset_text=SAMPLE_PMSET, wdutil_text=SAMPLE_WDUTIL)
        delta = diff_counters(before, after)
        self.assertEqual(delta["display_120hz"]["vbl_due"], 100)
        self.assertEqual(delta["display_120hz"]["vbl_miss"], 2)
        self.assertEqual(delta["display_120hz"]["vbl_miss_pct"], 2.0)
        self.assertEqual(delta["power_cstate"]["pc3"], 50)
        self.assertTrue(after["power_cstate"]["deep_pc_nonzero"])

    def test_color_counts_are_distinct(self):
        raw = dict(SAMPLE_SYSCTLS)
        raw["debug.nmxaccel_color_stats"] = (
            "plane_gamma=41 plane_gamma_id=30 plane_gamma_ok=9 degamma_ok=47 plane_gamma_fail=2")
        raw["debug.nmxaccel_color_unhandled"] = "0"
        panel = parse_counters(raw)["color_panel"]
        self.assertNotIn("plane_gamma_unhandled", panel)
        for k, v in dict(plane_gamma=41, plane_gamma_id=30, plane_gamma_ok=9, degamma_ok=47,
                         plane_gamma_fail=2, color_unhandled=0).items():
            self.assertEqual(panel[k], v)

    def test_session_core_reset_and_unknown(self):
        raw = dict(SAMPLE_SYSCTLS)
        raw["kern.bootsessionuuid"] = "boot-1"
        before = parse_counters(raw)
        self.assertEqual(before["power_cstate"]["cpu"], 9)
        self.assertEqual(before["boot_session_uuid"], "boot-1")
        raw["debug.nmxaccel_vbl_miss"] = "1"
        raw["debug.nmxaccel_vbl_due"] = "88308"
        raw["debug.flmhpm.cstate_info"] = "cpu=8 cc6=123 cc7=456 pc2=500"
        after = parse_counters(raw)
        delta = diff_counters(before, after)
        self.assertEqual(delta["display_120hz"]["vbl_miss"], "reset")
        self.assertIsNone(delta["display_120hz"]["vbl_miss_pct"])
        self.assertEqual(delta["power_cstate"]["pc2"], 200)
        for k in ("cc6", "cc7"):
            self.assertIsNone(delta["power_cstate"][k])
        after["power_cstate"]["cpu"] = 9
        self.assertEqual(diff_counters(before, after)["power_cstate"]["cc6"], 23)
        after["boot_session_uuid"] = "boot-2"
        self.assertEqual(diff_counters(before, after)["power_cstate"]["pc2"], "reset")
        for text in ("", "pc3=0", "pc3=0 pc6=0 pc7=0 pc8=0 pc9=0 pc10=0x1"):
            snap = parse_counters({"debug.flmhpm.cstate_info": text} if text else {})
            self.assertIsNone(snap["power_cstate"]["deep_pc_nonzero"])
            self.assertIn("pc3-10=unknown", format_compact(snap))

    def test_invalid_diff_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "base.json"
            for value in (None, "[]", "null", "{", "{}", '{"power_cstate": []}',
                          '{"display_120hz":{"vbl_due":true}}', '{"power_cstate":{"cpu":"9"}}'):
                if value is not None:
                    path.write_text(value)
                proc = subprocess.run([sys.executable, "-B", ROOT/"hacktion", "counters", "--diff", path],
                                      capture_output=True, text=True)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn("--diff", proc.stderr)
                self.assertNotIn("Traceback", proc.stderr)


if __name__ == "__main__":
    unittest.main()
