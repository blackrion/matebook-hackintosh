# SPDX-License-Identifier: MIT
import unittest
from scheduler.qos_placement_bench import summarize


class Placement(unittest.TestCase):
    def test_nearest_rank_and_unknown(self):
        rows = "interactive 9000 64 7\ninteractive 1000 0 8\nbackground 100 32 2\n"
        result = summarize(rows+"background 100 32 2", 2)
        self.assertEqual(result["interactive"], dict(n=2, p50_us=1, p95_us=9, p99_us=9,
                         jitter_us=8, cores={"P": 1, "unknown": 1}, apic={"7": 1, "8": 1}))
        self.assertEqual(result["background"]["cores"], {"E": 2})

    def test_reject_partial_or_invalid(self):
        for row in ("", "background -1 32 2", "other 1 0 0", "background 1 32 256"):
            with self.assertRaises(ValueError):
                summarize("interactive 10 64 0\n"+row, 1)
