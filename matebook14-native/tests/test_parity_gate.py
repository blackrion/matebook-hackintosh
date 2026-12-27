"""Offline fixtures only. No hardware data."""
import json
import subprocess
import sys
import unittest

from test_suite import evaluate, root, sample


class ParityGate(unittest.TestCase):
    def test_partial(self):
        result = evaluate(dict(route=1, age_ms=None, raw={}))
        self.assertEqual(result["status"], "UNVERIFIED")
        for group, checks in result["checks"].items():
            for key, row in checks.items():
                self.assertEqual(row["status"], "UNVERIFIED")
                self.assertTrue(row["reason"])
                self.assertFalse(result[group][key])
        result = evaluate(dict(overloads=1))
        self.assertEqual(result["status"], "FAIL")
        self.assertIn("overloads", result["reason"])

    def test_incomplete_runs(self):
        for group in ("drag", "local", "native"):
            d = sample()
            runs = d["drag"] if group == "drag" else d["apple"][group]["runs"]
            runs.pop()
            self.assertEqual(evaluate(d)["status"], "UNVERIFIED")

    def test_context(self):
        for key, value in [("source", v) for v in ("vm", "grok-vm", "unknown", None)] + [
            ("source_verified", 1), ("source_verified", False), ("protocol", "other"),
            ("model", "VirtualMac2,1"), ("hypervisor", "1")
        ]:
            d = sample()
            d["apple"][key] = value
            self.assertEqual(evaluate(d)["status"], "INCOMPARABLE")
        for side in ("local", "native"):
            for key, value in dict(kind="grok-vm", protocol="other", workload_version="other", hz=60,
                                   resolution=[1920, 1080], power="battery", runs=None).items():
                d = sample()
                d["apple"][side][key] = value
                self.assertEqual(evaluate(d)["status"], "INCOMPARABLE")
            for run_id in (" ", " local-1 ", "native-1"):
                d = sample()
                d["apple"][side]["runs"][0]["run_id"] = run_id
                self.assertEqual(evaluate(d)["status"], "INCOMPARABLE")
        d = sample()
        for key in ("source", "source_verified", "native", "local"):
            del d["apple"][key]
        res = evaluate(d)
        self.assertFalse(res["contract_passed"])
        self.assertFalse(res["apple_contract_passed"])
        for kind in ("matebook", "unknown", "vm"):
            d = sample()
            d["apple"]["native"]["kind"] = kind
            res = evaluate(d)
            self.assertEqual(res["status"], "INCOMPARABLE")
            self.assertFalse(res["contract_passed"])
            self.assertFalse(res["apple_contract_passed"])
        d = sample()
        d["apple"]["native"]["kind"] = "apple-physical"
        res = evaluate(d)
        self.assertTrue(res["contract_passed"])
        self.assertTrue(res["apple_contract_passed"])
        d = sample()
        del d["apple"]
        res = evaluate(d)
        self.assertEqual(res["status"], "UNVERIFIED")
        self.assertFalse(res["contract_passed"])
        self.assertFalse(res["apple_contract_passed"])

    def test_contracts(self):
        self.assertTrue(evaluate(sample())["contract_passed"])
        for key in evaluate(sample())["apple"]:
            for field, value in (("unit", "?"), ("metric", "?"), ("direction", "?"),
                                 ("native", 99), ("local", 99)):
                d = sample()
                d["apple"][key][field] = value
                self.assertEqual(evaluate(d)["checks"]["apple"][key]["status"], "INCOMPARABLE")
        d = sample()
        d["apple"]["cpu"].update(metric="latency", unit="GB/s")
        self.assertFalse(evaluate(d)["contract_passed"])
        for key, bad in (("graphics", -1), ("graphics", 0.5), ("cpu", 0),
                         ("power", True), ("network_storage", float("inf")),
                         ("compute_media", float("nan"))):
            d = sample()
            d["apple"]["native"]["runs"][0][key] = bad
            self.assertEqual(evaluate(d)["status"], "INCOMPARABLE")
        d = sample()
        del d["apple"]["local"]["runs"][1]["cpu"]
        self.assertEqual(evaluate(d)["status"], "UNVERIFIED")

    def test_direction(self):
        for key, value, status in (("graphics", 1, "FAIL"), ("cpu", 99, "PASS"),
                                   ("compute_media", 59, "FAIL"), ("compute_media", 61, "PASS")):
            d = sample()
            for run in d["apple"]["local"]["runs"]:
                run[key] = value
            d["apple"][key]["local"] = value
            result = evaluate(d)
            self.assertEqual(result["contract_status"], status)
            self.assertEqual(result["contract_passed"], status == "PASS")

    def test_fixture_passes_thresholds_but_never_certifies_a_machine(self):
        d = sample()
        for key in ("synthetic", "quick"):
            d.pop("synthetic", None)
            d[key] = True
            result = evaluate(d)
            self.assertTrue(result["contract_passed"])
            self.assertFalse(result["signoff"])
            self.assertFalse(result["apple_verified"])
            self.assertEqual(result["status"], "UNVERIFIED")
            del d[key]
        self.assertFalse(evaluate(d)["signoff"])  # historical fixture without a marker
        d["system_cts"]["video"]["direct"]["synthetic"] = True
        self.assertIn("synthetic", evaluate(d)["reason"])

    def test_capture_requires_both_host_identities_even_if_the_sample_is_renamed(self):
        d = sample()
        d.pop("synthetic", None)
        ref = d["apple"]
        ref.update(model="Reference", build="25G342", protocol="paired-v2")
        for key in ("native", "local"):
            ref[key]["protocol"] = ref["protocol"]
        self.assertFalse(evaluate(d)["signoff"])
        for side, kind in (("native", "apple-physical"), ("local", "matebook")):
            ref[side].update(model="Reference" if side == "native" else "Target",
                             kind=kind, hypervisor="0", build=ref["build"])
        # Only exercise the metadata contract here. No test issues a hardware certificate.
        self.assertIsNone(evaluate(dict(d, overloads=1))["capture_gap"])
        for side, change in (("local", dict(hypervisor=False)), ("native", dict(model="Other")),
                             ("local", dict(build="25F1")), ("native", dict(hypervisor=None)),
                             ("local", dict(model="VirtualMac2,1"))):
            with self.subTest(side=side, change=change):
                mixed = dict(ref, **{side: dict(ref[side], **change)})
                self.assertFalse(evaluate(dict(d, apple=mixed))["signoff"])

    def test_cli(self):
        for mode, data, code, status in (("diagnose", {}, 0, "UNVERIFIED"),
                                         ("signoff", {}, 1, "UNVERIFIED"),
                                         ("signoff", sample(), 1, "UNVERIFIED")):
            proc = subprocess.run(
                [sys.executable, "-B", root / "tools/perf-suite/ui_smoothness_6layer.py",
                 "--quick", "--json", "--mode", mode, "--evidence", "/dev/stdin"],
                input=json.dumps(data), text=True, capture_output=True)
            self.assertEqual(proc.returncode, code, proc.stderr)
            self.assertEqual(json.loads(proc.stdout)["status"], status)
