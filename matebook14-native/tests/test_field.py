"""Exercise the field verdict and strict CLI without touching a live display."""
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from hacktion_lib import field
from hacktion_lib.counters import collect_diagnostics, diff_counters, parse_counters


def window(miss=0, total=100):
    display = dict(pipe=0, epoch=1)
    visible = dict(screen_locked=False, display_awake=True)
    gpu = dict(missed_irq=0, watchdog_bans=1, fallback_wakeups=3)
    diagnostics = dict(boot_epoch=1, directories_scanned=2, scan_errors=0,
                       since_boot=dict(panic=0, shutdown_stall=0, hang_spin=0, ws_cpu=0, ws_ips=0))
    sample = dict(
        captured_utc="2026-12-26T16:00:00+00:00", window_s=5, windowserver_rss_mb=123,
        start=dict(boot_session_uuid="a", sleep_disabled=0, gpu_sync=gpu.copy(), **display, **visible),
        counters_after=dict(boot_session_uuid="a", diagnostics=diagnostics, display_120hz=display,
                            gpu_sync=gpu, power_cstate=dict(deep_pc_nonzero=True),
                            sched_io=dict(sleep_disabled=0), color_panel={}),
        delta=dict(display_120hz=dict(vbl_total=total, vbl_miss=miss, vbl_due=total, vbl_nophase=0,
                                      vbl_unknown=0, vbl_miss_pct=0, scan_n=600, flip_n=total),
                   gpu_sync=dict(missed_irq=0, watchdog_bans=0, fallback_wakeups=0),
                   power_cstate=dict(pc3=1, pc6=0, pc7=0, pc8=0, pc9=0, pc10=0)),
        powermetrics=dict(available=True, task_count=8, package_w=8,
                          pc_pct=dict(pc3=5, pc6=0, pc7=0, pc8=0, pc9=0, pc10=0),
                          dev_noise=dict(contaminated=False)), **visible)
    sample["verdict"] = field.evaluate_sample(sample)
    return sample


class FieldEvidence(unittest.TestCase):
    def test_replay_keeps_failures_and_exposes_missing_time_after_collector_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "lost.jsonl"
            row = window()
            path.write_text(json.dumps(row) + "\n")
            short = field.replay_soak([path], 60, 540*60)
            self.assertEqual(short["final_status"], "UNVERIFIED")
            self.assertEqual(short["measured_s"], 5)
            first = window(8)
            first["verdict"] = row["verdict"]
            second = dict(row, captured_utc="2026-12-26T16:20:00+00:00")
            content = json.dumps(first) + "\n" + json.dumps(second) + "\n" + '{"captured'
            path.write_text(content)
            result = field.replay_soak([path], 60, 1200)
            self.assertEqual(result["final_status"], "FAIL")
            self.assertEqual(result["samples"], 2)
            self.assertEqual(result["largest_unmeasured_gap_s"], 1195)
            self.assertIn("missing sampling interval", result["gaps"])
            self.assertTrue(any("malformed" in s for s in result["gaps"]))
            self.assertEqual(path.read_text(), content)

    def test_package_idle_exits_are_a_subset_of_interrupt_wakeups(self):
        raw = """Name ID CPU ms/s User% Deadlines (<2 ms, 2-5 ms) Wakeups (Intr, Pkg idle)
T3 Code Helper    644 11.30 35.30 15.0 0.0 95.0 30.0
kernel_task       0 22.70 0.00 1.0 0.0 28.0 5.0
"""
        with patch.object(field, "_run", return_value=(0, raw)):
            result = field.collect_powermetrics(2)
        self.assertEqual(result["total_wake_s"], 123)
        self.assertEqual(result["package_idle_wake_s"], 35)
        self.assertEqual(result["dev_noise"]["wake_s"], 95)
        self.assertFalse(result["dev_noise"]["contaminated"])

    def test_lock_is_not_login_and_missing_power_is_unknown(self):
        for raw, expected in (('"kCGSessionLoginDoneKey"=Yes', None),
                              ('"IOConsoleLocked" = Yes "kCGSessionLoginDoneKey"=Yes', True),
                              ('"IOConsoleLocked" = No', False)):
            with patch.object(field, "_run", return_value=(0, raw)):
                self.assertIs(field._screen_locked(), expected)
        for raw, expected in (("", None), ('"CurrentPowerState"=1,"MaxPowerState"=4', False),
                              ('"MaxPowerState"=4,"CurrentPowerState"=4', True)):
            with patch.object(field, "_run", return_value=(0, raw)):
                self.assertIs(field._display_awake(), expected)

    def test_missing_and_reset_cannot_pass_or_crash(self):
        self.assertEqual(window()["verdict"]["status"], "PASS")
        for key, value in (("screen_locked", True), ("screen_locked", None), ("display_awake", False),
                           ("powermetrics", {"available": False}), ("start", {})):
            with self.subTest(key=key, value=value):
                self.assertEqual(field.evaluate_sample(dict(window(), **{key: value}))["status"], "UNVERIFIED")
        for group, key in (("gpu_sync", "missed_irq"), ("gpu_sync", "watchdog_bans"),
                           ("display_120hz", "scan_n"), ("display_120hz", "vbl_total"),
                           ("display_120hz", "vbl_unknown"), ("display_120hz", "flip_n"),
                           ("power_cstate", "pc3")):
            for value in (None, "reset"):
                s = window()
                s["delta"][group][key] = value
                self.assertEqual(field.evaluate_sample(s)["status"], "UNVERIFIED")
        s = window()
        s["delta"]["power_cstate"]["pc3"] = 0
        self.assertEqual(field.evaluate_sample(s)["status"], "UNVERIFIED")
        self.assertFalse(field.summarize_soak([s])["deep_pc_advanced"])
        self.assertEqual(window(total=0)["verdict"]["status"], "UNVERIFIED")

    def test_active_window_and_soak_use_counts_instead_of_rounded_rates(self):
        self.assertEqual(window(1, 51)["verdict"]["status"], "PASS")
        self.assertEqual(window(1, 50)["verdict"]["status"], "FAIL")
        report = field.summarize_soak([window(5), window(0, 900)])
        self.assertEqual(report["final_status"], "FAIL")
        self.assertEqual(report["last_status"], "PASS")
        self.assertTrue(report["final_blockers"])
        self.assertEqual(report["visible_deadlines"]["weighted_pct"], .5)
        self.assertEqual(report["measured_s"], 10)
        self.assertFalse(report["signoff"])

    def test_watchdog_delta_and_gaps(self):
        s = window()
        s["delta"]["gpu_sync"]["watchdog_bans"] = 1
        self.assertEqual(field.evaluate_sample(s)["status"], "FAIL")
        totals = field.summarize_soak([s, s])["gpu_faults"]["watchdog_bans"]
        self.assertEqual(totals["within"], 2)
        self.assertEqual(totals["affected_windows"], 2)
        for key, value, state in (("watchdog_bans", 2, "FAIL"), ("missed_irq", 1, "FAIL"),
                                  ("watchdog_bans", 0, "UNVERIFIED")):
            next_sample = window()
            next_sample["start"]["gpu_sync"][key] = value
            self.assertEqual(field.summarize_soak([window(), next_sample])["final_status"], state)
        next_sample = window()
        next_sample["start"]["boot_session_uuid"] = "b"
        self.assertEqual(field.summarize_soak([window(), next_sample])["final_status"], "UNVERIFIED")

    def test_unchecked_deadlines_cannot_hide_real_misses(self):
        s = window(2, 200)
        s["delta"]["display_120hz"].update(vbl_due=99, vbl_nophase=1, vbl_unknown=100)
        s["verdict"] = field.evaluate_sample(s)
        self.assertEqual(s["verdict"]["status"], "FAIL")
        self.assertTrue(s["verdict"]["gaps"])
        invalid = window()
        invalid["start"]["epoch"] += 1
        invalid["verdict"] = field.evaluate_sample(invalid)
        self.assertEqual(field.summarize_soak([s, invalid])["visible_deadlines"],
                         dict(windows=1, total=100, unchecked=100, misses=2, weighted_pct=2))

    def test_user_sleep_timers_are_independent_of_sleepdisabled(self):
        pm = "SleepDisabled 0\n displaysleep 180 (display sleep prevented by caffeinate)\n sleep 0\n"
        row = parse_counters({}, pmset_text=pm)["sched_io"]
        self.assertEqual((row["sleep_disabled"], row["idle_sleep_minutes"], row["display_sleep_minutes"]),
                         (0, 0, 180))
        s = window()
        s["counters_after"]["sched_io"] = row
        self.assertIn("idle sleep timer off", " ".join(field.evaluate_sample(s)["warnings"]))
        s["delta"]["display_120hz"]["reuse_timeouts"] = 1
        self.assertEqual(field.evaluate_sample(s)["status"], "FAIL")

    def test_strict_exit_and_interruption(self):
        noisy = window()
        noisy["powermetrics"]["dev_noise"]["contaminated"] = True
        noisy["verdict"] = field.evaluate_sample(noisy)
        self.assertEqual(noisy["verdict"]["status"], "CONTAMINATED")
        for sample, expected in ((window(4), 1), (window(), 0), (noisy, 2), (window(total=0), 2)):
            with patch.object(field, "sample_once", return_value=sample), redirect_stdout(StringIO()), \
                    patch.object(sys, "argv", ["field", "--strict", "--json"]):
                self.assertEqual(field.main(), expected)
        for samples, expected in (([window(5), window()], 1), ([KeyboardInterrupt], 130)):
            out = StringIO()
            with patch.object(field, "sample_once", side_effect=samples), redirect_stdout(out), \
                    patch.object(sys, "argv", ["field", "--strict", "--json", "--soak-minutes", "1"]), \
                    patch.object(field.time, "monotonic", side_effect=[0, 0, 5, 5, 54, 61, 61]), \
                    patch.object(field.time, "sleep"):
                self.assertEqual(field.main(), expected)
            self.assertNotEqual(json.loads(out.getvalue())["summary"]["final_status"], "PASS")

    def test_report_event_time_retired_and_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "Retired").mkdir()
            (root / ".contents.panic").touch()
            (root / "PanicButton-2026-12-26-103030.ips").touch()
            for d in (root, root / "Retired"):
                (d / "Kernel-2026-12-24-131611.panic").touch()
            (root / "Retired" / "WindowServer-2026-12-26-120000.ips").touch()
            (root / "shutdown_stall_2026-12-25-110000_Test.shutdownStall").touch()
            now = time.mktime((2026, 12, 26, 13, 0, 0, 0, 0, -1))
            r = collect_diagnostics(now - 7200, now=now, dirs=(root,))
            self.assertEqual(r["last_7d"]["panic"], 1)
            self.assertEqual(r["last_24h"]["panic"], 0)
            self.assertEqual(r["last_7d"]["shutdown_stall"], 1)
            self.assertEqual(r["last_24h"]["shutdown_stall"], 0)
            self.assertEqual(r["since_boot"]["ws_ips"], 1)

    def test_live_kernel_format_mode_is_not_depth(self):
        data = {"debug.nmxaccel_depth": "3",
                "debug.nmxaccel_depth_stats": "mode=3 depth=1 promotions=2 two_surfaces=1",
                "debug.intelxe.stats": "bans 3 (watchdog 2)",
                "debug.intelxefb_frame_trace_summary": "pipe=0 epoch=1 scan_n=901 flip_n=700"}
        b = parse_counters(data)
        self.assertEqual(b["display_120hz"]["effective_depth"], 1)
        self.assertEqual(b["display_120hz"]["depth"], 3)
        data["debug.intelxe.stats"] = "bans 4 (watchdog 3)"
        data["debug.intelxefb_frame_trace_summary"] = "pipe=0 epoch=2 scan_n=902 flip_n=701"
        delta = diff_counters(b, parse_counters(data))
        self.assertEqual(delta["gpu_sync"]["watchdog_bans"], 1)
        self.assertEqual(delta["display_120hz"]["flip_n"], "reset")
