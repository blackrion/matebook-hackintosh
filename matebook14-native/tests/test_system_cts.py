"""Offline CTS, mixed-load and six-layer replay contracts."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SUITE = Path(__file__).resolve().parents[1] / "tools/perf-suite"
sys.path.insert(0, str(SUITE))
import mixed_criticality_bench as mixed
import probe_manifest as manifest
import system_cts_probe as cts
from ui_smoothness_6layer import evaluate
from test_suite import sample


def metrics():
    return dict(ui_p_ratio=.99, bg_p_ratio=.2, late=0, overloads=0,
                jitter_p99_us=25, ipc_p99_us=1000)


def observed():
    part = dict(status="observed", ms=1)
    return dict(evidence_mode="observed_auto", device="fixture", status="observed",
                matrix=dict(part, max_abs_error=0), blur=dict(part, peak=40, neighbor=20, sum=255),
                vision=dict(part, dimensions=768, distance=0, rectangles=1))


class SystemCTS(unittest.TestCase):
    def test_compile(self):
        self.assertEqual(manifest.source_path("compute").name, "mps_vision_probe.m")
        with tempfile.TemporaryDirectory() as tmp:
            self.assertTrue(cts.build("compute", tmp).is_file())

    def test_legacy(self):
        result = evaluate(sample())
        self.assertTrue(result["signoff"])
        self.assertEqual(result["evidence_mode"], "declared_boolean")
        self.assertEqual(result["evidence_modes"]["vision"], "declared_boolean")

    def test_compute_replaces_declarations(self):
        data = sample()
        del data["mps"], data["vision"]
        data["system_cts"] = {"compute": observed()}
        self.assertTrue(evaluate(data)["signoff"])
        data["system_cts"]["compute"]["vision"]["distance"] = .1
        self.assertEqual(evaluate(data)["status"], "FAIL")

    def test_partial_never_overrides_gate(self):
        for key in ("network", "storage", "peripherals", "power_thermal", "compute"):
            for value in (None, {}, cts.enumeration(["device"]), cts.enumeration([]),
                          dict(evidence_mode="observed_auto", cts_v_required=["soak"])):
                with self.subTest(key=key, value=value):
                    self.assertEqual(evaluate(dict(sample(), system_cts={key: value}))["status"], "UNVERIFIED")
            self.assertEqual(evaluate(dict(sample(), system_cts={key: dict(evidence_mode="failed")}))["status"], "FAIL")

    def test_missing_and_failed(self):
        for exc, mode in [(FileNotFoundError(), "unverified"), (OSError(), "failed"),
                          (subprocess.TimeoutExpired("probe", 1), "unverified")]:
            with patch.object(cts, "command", side_effect=exc):
                self.assertEqual(cts.collect(cts.wifi)["evidence_mode"], mode)
        with patch.object(cts, "profile", return_value=[{"Thunderbolt": "no_hardware"}]), \
             patch.object(cts, "storage", return_value={}), patch.object(cts, "command", return_value=""), \
             patch.object(cts, "compute", return_value=observed()), patch.object(cts, "power", return_value={}):
            data = cts.system_cts(True)
            self.assertEqual(data["peripherals"]["thunderbolt"]["evidence_mode"], "unverified")
            self.assertFalse(evaluate(dict(sample(), system_cts=data))["signoff"])

    def test_mixed_thresholds(self):
        base = metrics()
        ok = mixed.judge(base, dict(base, jitter_p99_us=40))
        self.assertEqual(ok["delta"]["jitter_p99_us"], 15)
        self.assertTrue(evaluate(dict(sample(), mixed_criticality=ok))["signoff"])
        for key, value in dict(late=1, overloads=1, ipc_p99_us=1000.01, ui_p_ratio=.98, bg_p_ratio=.21).items():
            row = mixed.judge(base, dict(base, **{key: value}))
            self.assertEqual(row["evidence_mode"], "failed")
            row["evidence_mode"] = "observed_auto"
            self.assertFalse(evaluate(dict(sample(), mixed_criticality=row))["signoff"])

    def test_mixed_invalid(self):
        for row in ({}, None, dict(metrics(), late=False), dict(metrics(), ipc_p99_us=float("nan")),
                    dict(metrics(), ui_p_ratio=1.1), dict(metrics(), overloads=-1)):
            self.assertEqual(mixed.judge(metrics(), row)["evidence_mode"], "unverified")

    def test_placement_diagnostics_and_legacy(self):
        audio = dict(synthetic=False, cycles=2, jitter_p99_us=25, late=0, overloads=0)
        old = dict(samples_each=2, ui_p=2, bg_p=1, utility_p=1, rtt_ns=[1500, 500])
        before = mixed.summarize(old, audio)
        self.assertEqual(before["ipc_p99_us"], 1.5)
        self.assertEqual(before["util_p_ratio"], .5)
        self.assertNotIn("bg_qos", before)
        extra = {name: dict(requested=q, reported=q, pth_priority=p, pth_curpri=p)
                 for name, q, p in (("ui_qos", 33, 31), ("bg_qos", 9, 4), ("utility_qos", 17, 20))}
        self.assertEqual(mixed.summarize(dict(old, **extra), audio), dict(before, **extra))
        self.assertEqual(mixed.judge(before, before)["score"], .9)

    def test_placement_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = cts.build("ipc", tmp)
            ipc = json.loads(subprocess.check_output([exe, "--ipc"], timeout=10))
            self.assertEqual(set(ipc), {"samples_each", "rtt_ns"})
            self.assertEqual(len(ipc["rtt_ns"]), 3000)
            proc = subprocess.run([exe, "64"], capture_output=True, timeout=10)
            if proc.returncode == 3:
                self.skipTest("Intel hybrid CPUID unavailable")
            proc.check_returncode()
            data = json.loads(proc.stdout)
            self.assertEqual(data["samples_each"], 64)
            self.assertEqual(len(data["rtt_ns"]), 64)
            for name, qos in (("ui", 33), ("bg", 9), ("utility", 17)):
                self.assertEqual(data[name+"_p"] + data[name+"_e"], 64)
                diag = data[name+"_qos"]
                self.assertEqual((diag["requested"], diag["reported"]), (qos, qos))
                for key in ("pth_priority", "pth_curpri"):
                    self.assertIsInstance(diag[key], int)

    def test_worker_policy_readback(self):
        with tempfile.TemporaryDirectory() as tmp:
            for policy, bg in (("darwin-bg", 1), ("nice", 0)):
                with mixed.pressure(tmp, 2, policy) as rows:
                    self.assertEqual([r["kind"] for r in rows], ["disk", "cpu", "cpu"])
                    for row in rows:
                        self.assertEqual(row["darwin_bg"], bg)
                        self.assertIsInstance(row["qos_class_self"], int)
                        self.assertIsInstance(row["nice"], int)

    def test_pressure_cleanup(self):
        children = []
        spawn = subprocess.Popen

        def record(*args, **kwargs):
            children.append(spawn(*args, **kwargs))
            return children[-1]

        with tempfile.TemporaryDirectory() as tmp, patch.object(subprocess, "Popen", side_effect=record):
            with self.assertRaises(KeyboardInterrupt):
                with mixed.pressure(tmp, 2):
                    raise KeyboardInterrupt
            self.assertEqual(len(children), 3)
            self.assertTrue(all(p.returncode is not None for p in children))
        self.assertFalse(Path(tmp).exists())
