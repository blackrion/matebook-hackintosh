"""Offline unit tests for `./hacktion counters` parser, formatter, and diff."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "matebook14-native/tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

from hacktion_lib.counters import diff_counters, format_compact, parse_counters


SAMPLE_SYSCTLS = {
    "debug.nmxaccel_vbl_due": "88307",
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
