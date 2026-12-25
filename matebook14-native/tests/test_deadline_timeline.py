from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/perf-suite"))
import frame_timeline as trace


PRESENT = """surface token enter_ns deadline_ns pending_hit ready_ns arm_ns live_ns hw_frame phase_known phase_miss steady cause
4 10 1000 5000 1 3000 4000 5100 10 1 0 1 4
5 11 6000 10000 1 8000 9000 10100 12 1 0 1 4
4 12 11000 12000 1 15000 16000 20000 14 1 1 1 2
5 13 21000 20500 1 23000 24000 29000 15 1 1 1 1
4 14 30000 33000 1 32000 34000 42000 17 1 1 1 3
"""
PRODUCER = """token surface producer_seq ready_tid marked_ns enter_ns deadline_ns settled_ns worker_ready_ns arm_ns live_ns cause
14 4 5 1 29000 30000 33000 31000 32000 34000 42000 3
13 5 4 1 19000 21000 20500 22000 23000 24000 29000 1
12 4 3 1 10000 11000 12000 14000 15000 16000 20000 2
11 5 2 1 5500 6000 10000 7500 8000 9000 10100 4
10 4 1 1 500 1000 5000 2500 3000 4000 5100 4
"""


class Deadlines(unittest.TestCase):
    def test_reordered_tokens(self):
        result = trace.deadlines(PRESENT, PRODUCER)
        self.assertEqual(result["joined"], 5)
        self.assertEqual(result["phase_misses"], 3)
        self.assertEqual([r["category"] for r in result["frames"]],
                         ["on_time", "multi_scan_no_miss", "producer_miss", "enter_miss", "arm_miss"])
        self.assertEqual(result["frames"][2]["stages_us"],
                         dict(enter_to_due=1, marked_to_settled=4, settled_overdue=2,
                              settled_to_worker_ready=1, worker_ready_to_arm=1, arm_to_live=4))
        self.assertEqual(result["frames"][3]["stages_us"]["enter_to_due"], -.5)
        self.assertEqual(result["phase_miss_us"]["settled_overdue"],
                         dict(n=3, p50=1.5, p95=2, p99=2, max=2))
        self.assertEqual(result["all_us"]["settled_overdue"]["p50"], 0)

    def test_rejections(self):
        duplicate = PRODUCER+PRODUCER.splitlines()[1]+"\n"
        result = trace.deadlines(PRESENT, duplicate.replace("13 5", "13 6"))
        self.assertEqual(result["rejected"], dict(missing_or_ambiguous_token=1, inconsistent_snapshot=1))
        self.assertEqual(trace.deadlines(PRESENT, PRODUCER.split("10 4 1 1")[0])["joined"], 4)
        with self.assertRaises(ValueError):
            trace.deadlines(PRESENT, PRODUCER+"1 2 3")

    def test_cutoff_and_unknown(self):
        out = trace.deadlines(PRESENT.replace("12 1 0 1 4", "12 0 0 1 4"), PRODUCER, 5100)
        self.assertEqual(out["joined"], 4)
        self.assertEqual(out["frames"][0]["category"], "unknown_phase")
        self.assertEqual(out["frames"][0]["scans"], 2)

    def test_percentiles(self):
        rows = [dict(stages_us=dict(stage=i)) for i in range(1, 101)]
        self.assertEqual(trace.deadline_stats(rows)["stage"], dict(n=100, p50=50.5, p95=95, p99=99, max=100))

    def test_deadline_trace_module_reexports(self):
        import deadline_trace
        for sym in ("SHARED", "PRESENT", "PRODUCER", "trace_table",
                    "deadline_stats", "deadlines", "sample_deadlines"):
            self.assertIs(getattr(trace, sym), getattr(deadline_trace, sym))


if __name__ == "__main__":
    unittest.main()
