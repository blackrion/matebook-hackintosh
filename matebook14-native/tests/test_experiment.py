import copy
import json
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/perf-suite"))
import experiment as exp


def cli(*args, stdin=None):
    p = subprocess.run([sys.executable, "-B", exp.__file__, *args], input=stdin,
                       capture_output=True, text=True, timeout=10)
    return p.returncode, json.loads(p.stdout)


def run_args(b, pairs=6):
    return ["run", "--a", json.dumps(["printf", '{"x":0}']), "--b", json.dumps(b),
            "--metric", "x", "--unit", "ms", "--direction", "lower", "--pairs", str(pairs)]


class Experiment(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code, cls.bad = cli(*run_args(["printf", '{"x":1}']))

    def test_replay_zero_and_order(self):
        self.assertEqual(self.code, 1)
        e = copy.deepcopy(self.bad)
        self.assertEqual("".join(s["arm"] for s in e["samples"]), "ABBA" * 3)
        expected = e["summary"]
        self.assertEqual(expected["ci95"], [1, 1])
        self.assertEqual(expected["noise_mad"], 0)
        e["summary"] = {"status": "no_regression"}
        with patch.object(exp.subprocess, "Popen", side_effect=AssertionError):
            self.assertEqual(exp.compare(e), expected)
        self.assertEqual(cli("compare", "-", stdin=json.dumps(e)), (1, expected))

    def test_paired_stats_and_direction(self):
        e = copy.deepcopy(self.bad)
        for s in e["samples"]:
            if s["arm"] == "B":
                s["value"] = s["pair"]
        result = exp.compare(e)
        self.assertEqual(result["degradation"], {"median": 2.5, "p95": 5, "p99": 5})
        self.assertEqual(result["noise_mad"], 1.5)
        self.assertEqual(result["status"], "inconclusive")
        e["direction"] = "higher"
        for s in e["samples"]:
            s["direction"] = "higher"
        self.assertEqual(exp.compare(e)["exit_code"], 0)

    def test_reject_invalid_evidence(self):
        for key, value in (("value", True), ("value", "1"), ("value", float("inf")),
                           ("value", None), ("pair", False), ("arm", "B"), ("unit", "s"),
                           ("metric", "y"), ("synthetic", True), ("direction", "higher")):
            e = copy.deepcopy(self.bad)
            e["samples"][0][key] = value
            with self.assertRaises(ValueError):
                exp.compare(e)
        for raw in ['{"x":1,"x":2}', 'NaN', '1e999', '{}', '[]']:
            self.assertEqual(cli("compare", "-", stdin=raw)[0], 2)

    def test_failures_and_bounds(self):
        for cmd, reason in [(["false"], "exit"), (["sleep", "2"], "timeout"),
                            (["printf", '{"x":true}'], "invalid_probe"),
                            (["printf", '{"x":1,"unit":"s"}'], "invalid_probe"),
                            (["printf", '{"x":1,"synthetic":true}'], "invalid_probe"),
                            (["printf", '{"x":1,"ok":false}'], "invalid_probe"),
                            (["printf", '{"x":1,"x":2}'], "invalid_probe")]:
            t_arg = "0.1" if reason == "timeout" else "2.0"
            code, e = cli(*run_args(cmd, 1), "--timeout", t_arg)
            self.assertEqual(code, 2)
            self.assertEqual(e["samples"][1]["error"], reason)
            self.assertEqual(e["summary"]["valid_pairs"], 0)
        for extra in (["--pairs", "101"], ["--timeout", "nan"], ["--timeout", "301"], ["--a", "[]"]):
            self.assertIn("error", cli(*run_args(["false"]), *extra)[1])
        code, e = cli(*run_args(["printf", '{"x":0}'], 5))
        self.assertEqual(code, 2)
        self.assertTrue(e["summary"]["insufficient"])

    def test_history(self):
        good = copy.deepcopy(self.bad)
        good["started_ns"] -= 1
        for s in good["samples"]:
            s["value"] = 0
        with patch.object(exp, "load", {"good": good, "bad": self.bad}.__getitem__):
            result, code = exp.bisect(["good", "bad"])
            self.assertEqual((code, result["interval"]), (1, ["good", "bad"]))
            with self.assertRaises(ValueError):
                exp.bisect(["bad", "good"])
            good["environment"]["release"] = "other"
            with self.assertRaises(ValueError):
                exp.bisect(["good", "bad"])


if __name__ == "__main__":
    unittest.main()
