"""Unit tests for matebook14-native/tools/frame-pacing/report.py (Issue #1/#4 sign-off)."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/frame-pacing"))

from report import parse_present_window, report, report_series


def make_drag_round(
    *,
    run_id="run-1",
    seconds=30,
    start=100,
    good_flips=None,
    good_scans=None,
    epoch_before=7,
    epoch_after=7,
    pipe_before=0,
    pipe_after=0,
    tile4_delta=None,
    dpt_delta=None,
    plane_faults_after=0,
    vbl_miss_before=5,
    vbl_miss_after=5,
    mark_p99_us=4200,
    mark_over_8333us=0,
    intervals=None,
    include_present_window=True,
    include_metrics=True,
):
    n = int(round(seconds * 120))
    if good_flips is None:
        good_flips = n
    if good_scans is None:
        good_scans = n
    if tile4_delta is None:
        tile4_delta = n
    if dpt_delta is None:
        dpt_delta = n
    if intervals is None:
        intervals = [1000.0 / 120.0] * n

    def ft_line(pipe, epoch, scan_n, scan_dhw1, flip_n, flip_dhw1, t4_n, dpt_n):
        flip_iv = max(flip_n - 1, 0)
        dhw2 = max(0, flip_iv - flip_dhw1)
        return (
            f"pipe={pipe} epoch={epoch} scan_n={scan_n} scan_dhw1={scan_dhw1} "
            f"flip_n={flip_n} flip_dhw1={flip_dhw1} flip_dhw2={dhw2} "
            f"flip_dhw_gt2=0 tile4_n={t4_n} dpt_n={dpt_n}"
        )

    before = {
        "intelxefb_frame_trace_summary": ft_line(
            pipe_before, epoch_before, start, max(start - 1, 0),
            start, max(start - 1, 0), start, start,
        ),
        "intelxefb_tile4_stats": (
            "dpt_enabled=1 fault_fallback=0 underruns=0 plane_faults=0 ats_faults=0"
        ),
        "intelxe.surfvram_stats": "surfvram 2 (budget 1024 MB)",
        "nmxaccel_vbl_miss": vbl_miss_before,
    }
    after = {
        "intelxefb_frame_trace_summary": ft_line(
            pipe_after, epoch_after, start + n, max(start - 1, 0) + good_scans,
            start + n, max(start - 1, 0) + good_flips, start + tile4_delta, start + dpt_delta,
        ),
        "intelxefb_tile4_stats": (
            f"dpt_enabled=1 fault_fallback=0 underruns=0 plane_faults={plane_faults_after} ats_faults=0"
        ),
        "intelxe.surfvram_stats": "surfvram 2 (budget 1024 MB)",
        "nmxaccel_vbl_miss": vbl_miss_after,
    }
    if include_present_window and mark_p99_us is not None:
        after["nmxaccel_present_window"] = (
            f"mark n 256 p50 2100 p95 3800 p99 {mark_p99_us} max {mark_p99_us + 200} "
            f"over_8333us {mark_over_8333us} over_16667us 0 | "
            f"flip n 256 p50 3200 p95 7100 p99 7783 max 8134 over_8333us 0 over_16667us 0 | "
            f"total n 256 p50 5300 p95 10900 p99 11983 max 12300 over_8333us 12 over_16667us 0 | "
            f"wait_src present_max_us=5000 other_max_us=4200 pending_timeouts=0"
        )
    doc = dict(
        run_id=run_id,
        schema=1,
        clock="CADisplayLink",
        target_hz=120,
        visibility=dict(checks=2, awake_unlocked=2, draws=len(intervals), visible=len(intervals), maximum_hz=120),
        interval_ms=intervals,
        before=before,
        after=after,
    )
    if include_metrics:
        ordered = sorted(intervals)
        over_16 = sum(1 for x in ordered if x > 16.67)
        doc["metrics"] = {
            "avg_fps": 1000.0 * len(ordered) / sum(ordered),
            "p99_ms": ordered[int(len(ordered) * 0.99) - 1],
            "over_16.67_pct": 100.0 * over_16 / len(ordered),
        }
    return doc


class TestFramePacingReport(unittest.TestCase):
    def test_series_rejects_smoke_and_unknown_visibility_despite_perfect_counters(self):
        docs = [make_drag_round(run_id=str(i), start=4000*i + 100) for i in range(3)]
        self.assertTrue(report_series(docs)["signoff"])
        for change in (dict(clock="CVDisplayLink"), dict(visibility={}), dict(quick=True), dict(synthetic=True)):
            with self.subTest(change=change):
                result = report_series([dict(docs[0], **change), *docs[1:]])
                self.assertFalse(result["signoff"])
                self.assertTrue(result["reasons"])

    def test_parse_present_window_live_format(self):
        raw = (
            "mark n 256 p50 5034 p95 7946 p99 8960 max 9700 over_8333us 11 over_16667us 0 | "
            "flip n 256 p50 3262 p95 7104 p99 7783 max 8134 over_8333us 0 over_16667us 0 | "
            "total n 256 p50 8313 p95 13418 p99 13611 max 13778 over_8333us 47 over_16667us 0 | "
            "wait_src present_max_us=101072 other_max_us=101008 pending_timeouts=6"
        )
        pw = parse_present_window(raw)
        self.assertEqual(pw["mark"]["p99"], 8960)
        self.assertEqual(pw["mark"]["over_8333us"], 11)
        self.assertEqual(pw["flip"]["p99"], 7783)
        self.assertEqual(pw["total"]["p99"], 13611)
        self.assertEqual(pw["wait_src"]["pending_timeouts"], 6)

    def test_single_round_pass_and_issue_verdicts(self):
        out = report(make_drag_round(mark_p99_us=4200))
        self.assertTrue(out["engineering"])
        self.assertTrue(out["ultimate"])
        self.assertAlmostEqual(out["R_flip"], 1.0)
        self.assertAlmostEqual(out["R_scan"], 1.0)
        self.assertTrue(out["direct_scanout"])
        self.assertEqual(out["plane_faults"], 0)
        self.assertEqual(out["over_16.67_pct"], 0.0)
        self.assertEqual(out["mark_p99_us"], 4200)
        self.assertTrue(out["issue_signoff"]["issue1"]["pass"])
        self.assertTrue(out["issue_signoff"]["issue4"]["pass"])
        self.assertEqual(out["issue_signoff"]["issue4"]["status"], "PASS")

    def test_single_round_cross_epoch_rejected(self):
        out = report(make_drag_round(epoch_before=7, epoch_after=8))
        self.assertEqual(out["gap"], "epoch/pipe changed")
        self.assertFalse(out["engineering"])
        self.assertFalse(out["ultimate"])
        self.assertFalse(out["issue_signoff"]["issue1"]["same_epoch"])
        self.assertFalse(out["issue_signoff"]["issue1"]["pass"])

    def test_single_round_mark_p99_threshold_and_missing_telemetry(self):
        high = report(make_drag_round(mark_p99_us=8960, mark_over_8333us=11))
        self.assertTrue(high["issue_signoff"]["issue1"]["pass"])
        self.assertEqual(high["issue_signoff"]["issue4"]["status"], "FAIL")
        self.assertFalse(high["issue_signoff"]["issue4"]["pass"])

        edge = report(make_drag_round(mark_p99_us=8333))
        self.assertEqual(edge["issue_signoff"]["issue4"]["status"], "PASS")

        missing = report(make_drag_round(include_present_window=False))
        self.assertTrue(missing["engineering"])
        self.assertIsNone(missing["mark_p99_us"])
        self.assertEqual(missing["issue_signoff"]["issue4"]["status"], "UNVERIFIED")

    def test_single_round_faults_and_metrics_tamper_rejected(self):
        faulted = report(make_drag_round(plane_faults_after=1))
        self.assertFalse(faulted["tile_ok"])
        self.assertEqual(faulted["plane_faults"], 1)
        self.assertFalse(faulted["engineering"])
        self.assertFalse(faulted["issue_signoff"]["issue1"]["plane_faults_zero"])

        doc = make_drag_round()
        doc["metrics"]["over_16.67_pct"] = 5.0  # disagrees with interval_ms
        tampered = report(doc)
        self.assertFalse(tampered["metrics_consistent"])
        self.assertFalse(tampered["engineering"])

    def test_series_3x30s_signoff_pass(self):
        runs = [
            make_drag_round(run_id=f"r{i}", start=100 + i * 4000, mark_p99_us=4000 + i * 100)
            for i in range(3)
        ]
        res = report_series(runs)
        self.assertTrue(res["signoff"])
        self.assertTrue(res["engineering"])
        self.assertTrue(res["ultimate"])
        self.assertTrue(res["all_rounds_same_epoch"])
        self.assertTrue(res["non_overlapping"])
        self.assertEqual(res["rounds_count"], 3)
        self.assertAlmostEqual(res["total_seconds"], 90.0, places=3)
        self.assertEqual(res["mark_p99_us"], 4200)
        self.assertEqual(res["plane_faults"], 0)
        self.assertEqual(res["reasons"], [])

    def test_series_rejects_cross_epoch_overlap_short_and_mark_p99(self):
        # Cross-epoch in round 2
        cross = [
            make_drag_round(run_id="r0", start=100),
            make_drag_round(run_id="r1", start=4100, epoch_before=7, epoch_after=8),
            make_drag_round(run_id="r2", start=8100, epoch_before=8, epoch_after=8),
        ]
        r_cross = report_series(cross)
        self.assertFalse(r_cross["signoff"])
        self.assertFalse(r_cross["engineering"])
        self.assertTrue(any("epoch/pipe changed" in x for x in r_cross["reasons"]))

        # Overlapping counters in same epoch
        overlap = [
            make_drag_round(run_id="r0", start=100),
            make_drag_round(run_id="r1", start=3000),  # 100 + 3600 = 3700 > 3000
            make_drag_round(run_id="r2", start=8000),
        ]
        r_ov = report_series(overlap)
        self.assertFalse(r_ov["signoff"])
        self.assertFalse(r_ov["non_overlapping"])

        # Short rounds (< 30s) fail 3x30s signoff
        short = [make_drag_round(run_id=f"s{i}", seconds=5, start=100 + i * 1000) for i in range(3)]
        self.assertFalse(report_series(short)["signoff"])
        self.assertTrue(report_series(short, min_round_seconds=2.0)["signoff"])

        # High producer mark_p99_us fails Issue #4 -> fails series signoff
        slow_prod = [
            make_drag_round(run_id=f"p{i}", start=100 + i * 4000, mark_p99_us=9100 if i == 1 else 4000)
            for i in range(3)
        ]
        r_slow = report_series(slow_prod)
        self.assertTrue(r_slow["issue_signoff"]["issue1"]["pass"])
        self.assertEqual(r_slow["issue_signoff"]["issue4"]["status"], "FAIL")
        self.assertFalse(r_slow["signoff"])

    def test_cli_single_and_multi_file(self):
        script = ROOT / "tools/frame-pacing/report.py"
        with tempfile.TemporaryDirectory(prefix="matebook14-native-fp-") as tmp:
            paths = []
            for i in range(3):
                p = Path(tmp) / f"run{i}.json"
                p.write_text(json.dumps(make_drag_round(run_id=f"cli-{i}", start=100 + i * 4000)))
                paths.append(str(p))

            # Single file (backward-compatible CLI)
            cp1 = subprocess.run([sys.executable, "-B", str(script), paths[0]], text=True, capture_output=True)
            self.assertEqual(cp1.returncode, 0, cp1.stderr)
            d1 = json.loads(cp1.stdout)
            self.assertTrue(d1["engineering"])
            self.assertTrue(d1["issue_signoff"]["issue1"]["pass"])

            # 3-file series CLI
            cp3 = subprocess.run([sys.executable, "-B", str(script), *paths], text=True, capture_output=True)
            self.assertEqual(cp3.returncode, 0, cp3.stderr)
            d3 = json.loads(cp3.stdout)
            self.assertEqual(d3["mode"], "series")
            self.assertTrue(d3["signoff"])
            self.assertEqual(d3["rounds_count"], 3)

            # Single file with --require-mark-p99 fails when mark_p99 > 8333
            bad_p = Path(tmp) / "slow.json"
            bad_p.write_text(json.dumps(make_drag_round(run_id="slow", mark_p99_us=9000)))
            cp_bad = subprocess.run(
                [sys.executable, "-B", str(script), "--require-mark-p99", str(bad_p)],
                text=True, capture_output=True,
            )
            self.assertEqual(cp_bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
