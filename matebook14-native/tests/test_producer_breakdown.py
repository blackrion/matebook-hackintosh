from pathlib import Path
import json
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/perf-suite"))
from producer_breakdown import analyze


class Breakdown(unittest.TestCase):
    def test_weighted_logs_and_nested_samples(self):
        result = analyze("""pid 4 NVMTL: PRODTIME cb_count=2 commit_to_done_ns=9000 submit_to_fence_ns=8000 ws_lock_wait_ns=500 fence_to_mark_ns=1000 gpu_hw_ns=7000 folded_p4=2 folded_p4_bytes=20
PRODTIME cb_count=1 commit_to_done_ns=1000 commit_to_submit_ns=1000 folded_p4=1 folded_p4_bytes=10
GPUTIME 3.00 s: 330 frames (110 fps), GPU busy in this process 31.5% of wall
GPUTIME  by kind/frame: render passes 1.500 ms (5.0/frame) | transfers 0.300 ms (2.0/frame)""")
        self.assertEqual(result["recommended_step4_target"], "gpu_render_pass_or_barriers")
        self.assertEqual(result["stages_pct"]["submit_to_fence_us"], 80)
        self.assertEqual(result["cb_count"], 3)
        self.assertEqual(result["copy_kind"]["folded_p4"], {"count": 3, "copy_bytes": 30})
        self.assertEqual(result["gputime_busy_pct"], [31.5])
        self.assertEqual(result["gputime_by_kind"][0]["ms"]["transfers"], 0.3)
        self.assertEqual(result["unaccounted_pct"], 0)

    def test_strict_thresholds(self):
        def sample(finish):
            return analyze(json.dumps(dict(commit_to_done_us=100, queue_wait_us=25,
                                           copy_prep_us=25, submit_to_fence_us=25,
                                           mark_to_finish_us=finish)))
        self.assertIsNone(sample(25)["recommended_step4_target"])
        self.assertFalse(sample(20)["coverage_ok"])
        self.assertTrue(sample(20.01)["coverage_ok"])
        self.assertFalse(sample(26)["coverage_ok"])

    def test_snapshot_and_cohort(self):
        for key, target in (("copy_prep_us", "surface_copy_or_readback"),
                            ("fence_to_mark_us", "cpu_fence_to_mark_or_locks"),
                            ("commit_to_submit_us", "queue_submit_ahead")):
            data = {"cb_count": 4, "capture_wait_cbs": 3, "stages": {
                "commit_to_done_us": {"sum_ns": 40000}, key: {"mean": 10, "count": 4},
                "capture_cb_us": {"mean": 10, "count": 3}}}
            result = analyze(json.dumps(data))
            self.assertEqual(result["recommended_step4_target"], target)
            self.assertEqual(result["stages_pct"]["capture_cb_us"], 75)
        result = analyze("PRODTIME commit_to_done_us=100 capture_wait_us=95 submit_to_fence_us=60 copy_prep_us=40")
        self.assertEqual(result["recommended_step4_target"], "capture_sync_wait")

    def test_independent_kernel_observations(self):
        result = analyze("GPUTIME GPU busy in this process 50.0% of wall",
                         "jobtime 1, jobs 2; average (max) us: gpu 2.1 (3.2)",
                         "debug.nmxaccel_producer_trace: token enter_ns settled_ns\n1 1000 3000\n2 5000 0")
        self.assertEqual(result["jobtime_us"]["gpu"]["max"], 3.2)
        self.assertEqual(result["enter_to_settled_us"]["mean"], 2)
        self.assertFalse(result["coverage_ok"])
        self.assertIsNone(result["recommended_step4_target"])

    def test_invalid_measurements(self):
        for data in ({"commit_to_done_us": 0}, {"commit_to_done_us": 10, "copy_prep_us": -1}):
            with self.assertRaises(ValueError):
                analyze(json.dumps(data))
