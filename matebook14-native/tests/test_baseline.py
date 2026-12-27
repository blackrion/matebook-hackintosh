"""Portable evidence and packaging tests. No physical measurements."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

NATIVE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(NATIVE / "tools/perf-suite"))
import baseline as b


def bundle(kind):
    host = dict(kind=kind, build="build", model=kind, hypervisor="1" if kind == "grok-vm" else "0",
                arch="arm64", hz=120, resolution=[2880, 1920], low_power=False, thermal=0)
    runs = []
    for i in range(3):
        samples = dict(pixel=dict(rc=0, raw=dict(passed=21, failed=[])),
                       gpu=dict(rc=0, raw=dict(vec4_GBs=[30, 34, 32][i], glass9_Gpix_s=1, surface_roundtrip_us=500,
                                              verified_values=8<<23, elements=1<<23, repetitions=16,
                                              verified_surface_pixels=512**2)))
        runs.append(dict(run_id=kind + str(i), samples=samples, power="ac", end_power="ac"))
    return dict(protocol=b.PROTOCOL, host=host, workload="a"*64, quick=False, runs=runs)


class Baseline(unittest.TestCase):
    def test_video_initialization_is_not_interchangeable(self):
        self.assertEqual(b.args_for("video", True), ["--json"])
        self.assertEqual(b.args_for("video_metal", True), ["--metal-first", "--json"])
        row = dict(rc=0, raw=dict(status="observed", frames=24, hardware_encode=True,
                   hardware_decode=True, first_frame_ms=12, encode_fps=100, decode_fps=200))
        # The original v1 format has no startup breakdown and is direct only.
        self.assertEqual(b.extract("video", row, False)["encode_fps"], 100)
        with self.assertRaises(ValueError):
            b.extract("video_metal", row, False)
        row["raw"].update(bootstrap="metal-first", metal_init_ms=50, metal_device="fixture",
                          startup_to_first_frame_ms=65)
        with self.assertRaises(ValueError):
            b.extract("video", row, False)
        self.assertEqual(b.extract("video_metal", row, False)["startup_to_first_frame_ms"],65)
        for key, value in (("hardware_encode",False), ("hardware_decode",False),
                           ("startup_to_first_frame_ms",61), ("metal_device",None),
                           ("metal_init_ms", -1), ("frames",23)):
            invalid = dict(row, raw={**row["raw"], key:value})
            with self.assertRaises(ValueError):
                b.extract("video_metal", invalid, False)

    def test_no_vm_parity(self):
        vm, machine = bundle("grok-vm"), bundle("matebook")
        vm["host"].update(hz=60, model="VirtualMac2,1")
        result = b.compare(vm, machine)
        self.assertFalse(result["signoff"])
        self.assertEqual(result["probes"]["pixel"]["status"], "PASS")
        self.assertEqual(result["probes"]["gpu"]["status"], "INCOMPARABLE")
        vm["host"]["kind"] = "apple-physical"
        with self.assertRaises(ValueError):
            b.report(vm)

    def test_comparable_runs(self):
        a, m = bundle("apple-physical"), bundle("matebook")
        self.assertEqual(b.compare(a, m)["probes"]["gpu"]["delta"]["vec4_GBs"]["candidate_minus_reference"], 0)
        self.assertEqual(b.compare(a, a)["probes"]["pixel"]["status"], "INCOMPARABLE")
        for key, value in (("workload", "b"*64), ("runs", m["runs"][:2])):
            self.assertEqual(b.compare(a, dict(m, **{key:value}))["probes"]["gpu"]["status"], "INCOMPARABLE")
        m["runs"][0]["end_power"] = "battery"
        self.assertEqual(b.compare(a, m)["probes"]["gpu"]["status"], "INCOMPARABLE")
        m["runs"][1]["run_id"] = m["runs"][0]["run_id"]
        with self.assertRaises(ValueError):
            b.report(m)

    def test_workload_shape_and_audio_coverage(self):
        m = bundle("matebook")
        self.assertEqual(b.report(dict(m, quick=True))["probes"]["gpu"]["status"], "UNVERIFIED")
        short = bundle("matebook")
        short["quick"] = True
        for run in short["runs"]:
            run["samples"]["gpu"]["raw"].update(verified_values=8<<20, elements=1<<20, repetitions=3)
        self.assertEqual(b.compare(bundle("apple-physical"), short)["probes"]["gpu"]["status"], "INCOMPARABLE")
        m["runs"][0]["samples"]["gpu"]["raw"]["verified_values"] = 1
        self.assertEqual(b.report(m)["probes"]["gpu"]["status"], "UNVERIFIED")
        audio = dict(synthetic=False, frames=512, sample_rate=44100, span_s=10, cycles=861,
                     jitter_p99_us=30, late=0, overloads=0)
        self.assertEqual(b.extract("audio", dict(rc=0, raw=audio), False)["late"], 0)
        for change in (dict(cycles=1), dict(span_s=2), dict(synthetic=True), dict(frames=True)):
            with self.assertRaises(ValueError):
                b.extract("audio", dict(rc=0, raw=dict(audio, **change)), False)

    def test_recompute(self):
        m = bundle("matebook")
        data = b.report(m)["probes"]
        self.assertEqual(data["gpu"]["metrics"]["vec4_GBs"]["median"], 32)
        m["runs"][0]["samples"]["pixel"] = dict(rc=1, raw=dict(passed=20, failed=[{"case":1}]))
        self.assertEqual(b.report(m)["probes"]["pixel"]["status"], "FAIL")
        for value in (None, False, -1, 0, float("nan"), float("inf"), 10**400):
            m["runs"][0]["samples"]["gpu"]["raw"]["vec4_GBs"] = value
            self.assertEqual(b.report(m)["probes"]["gpu"]["status"], "UNVERIFIED")
        for key, raw in (("audio", {"synthetic": True}), ("video", {"status":"unverified"}),
                         ("ipc", {"rtt_ns":[1000]}), ("drag", {"interval_ms":[10]})):
            with self.assertRaises(ValueError):
                b.extract(key, dict(rc=0, raw=raw), False)

    def test_stale_power(self):
        for age, expected in ((100, 5000), (2001, None)):
            raw = f"vsmc=1 p_pkg_state=valid p_pkg_age_ms={age} p_pkg=5000mW"
            with patch.object(b, "query", return_value=None), patch(
                    "smc_snapshot.fresh_snapshot", return_value=(raw, {"reads": 1})):
                obs = b.observe(1)
                self.assertIs(obs["signoff"], False)
                self.assertEqual(obs["median_package_mw"], expected)

    def test_portable_script(self):
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "probe.py"
            script.write_bytes(subprocess.check_output([sys.executable, "-B", b.__file__, "pack"]))
            self.assertNotIn(str(NATIVE).encode(), script.read_bytes())
            cmd = [sys.executable, "-B", script]
            bad = subprocess.run([*cmd, "collect", "--kind", "apple-physical"], cwd=tmp, capture_output=True)
            self.assertEqual(bad.returncode, 2)
            evidence = Path(tmp) / "run.json"
            evidence.write_text(json.dumps(bundle("grok-vm")))
            data = json.loads(subprocess.check_output([*cmd, "report", evidence], cwd=tmp))
            self.assertEqual(data["host"]["kind"], "grok-vm")
            self.assertFalse(data["signoff"])


if __name__ == "__main__":
    unittest.main()
