import json
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools/perf-suite"))
import native_mac_gate as gate


def telemetry(n):
    header = "us <=32,64,128,256,512,1000,2000,4000,8333,16667,over\n"
    def bins(key):
        return f"{key} bins={n},0,0,0,0,0,0,0,0,0,0 n={n} max_us=0\n"
    return dict(zip(gate.KEYS, [
        "version_fallback=0\n"+''.join(
            f"{group} pending={100*n} ready=0 phase_miss={miss*n} nophase_miss=0 op4_errors=0 aborted=0\n"
            for group, miss in (("first",5),("steady",2))),
        header+''.join(bins("sync."+k) for k in ("timeout_race","fallback","client_reacquire","call")),
        header+''.join(bins(f"{a}.{b}.{c}") for a in ("linear","tile4") for b in ("normal","scanout")
                       for c in ("vmMap","total"))+"dirty_family_trylock_busy=0",
        header+f"unlocked=0 no_period=0 over_2_periods=0 op4={n}\n"+bins("vbl.irq_to_thread"),
        f"epoch=1 scan_n={1000*n} scan_dhw1={995*n} flip_n={n} flip_dhw1={n} flip_dhw2=0 flip_dhw_gt2=0 tile4_n={n} dpt_n={n}",
        "plane_faults=0 underruns=0",
        " | ".join(f"{k} n {n} avg 10 max 20" for k in "gap take mark l2 flip finish total".split()),
        "3", "0"]))


class Gate(unittest.TestCase):
    def test_webkit_context_creation_without_pixels_is_a_failure(self):
        samples = [dict(error=0, lost=False, rgba=rgba) for rgba in ([0,255,0,255], [255,0,0,255])]
        record = dict(status="observed", result=dict(visible=True, context=True, canvas=[0,255,0,255], webgl=samples),
                      visibility=dict(draws=2, visible=2, maximum_hz=120, awake_unlocked=2, checks=2))
        with tempfile.TemporaryDirectory() as tmp, patch.object(gate.cts, "build", return_value="webkit"), \
                patch.object(gate.sp, "run") as run:
            def grade():
                run.return_value = subprocess.CompletedProcess([], 0, json.dumps(record), "")
                return gate.webkit_pixels(Path(tmp))[0]
            self.assertEqual(grade(), "PASS")
            samples[0].update(error=37442, lost=True, rgba=[0]*4)
            self.assertEqual(grade(), "FAIL")
            record["visibility"]["visible"] = 0
            self.assertEqual(grade(), "UNVERIFIED")

    def test_core_image_requires_complete_comparison_even_when_reported_successful(self):
        rows = [dict(case=name, reference_ok=True, nonopaque=0, max=0, p999=0,
                     channels=4 * (384*255 if name == "lanczos" else 769*511))
                for name in ("identity", "source-over-P3", "blur", "adjust", "sepia", "tone-curve", "lanczos")]
        with tempfile.TemporaryDirectory() as tmp, patch.object(gate.cts, "build", return_value="image"), \
                patch.object(gate.sp, "run") as run:
            def result():
                report = dict(device="test", reference="Core Image software RGBAh", status="observed", cases=rows)
                run.return_value = subprocess.CompletedProcess([], 0, json.dumps(report), "")
                return gate.image_reference(Path(tmp))[0]
            self.assertEqual(result(), "PASS")
            rows[-1]["max"] = 30
            self.assertEqual(result(), "FAIL")
            rows[-1].update(max=2, channels=4)
            self.assertEqual(result(), "UNVERIFIED")

    def test_pixel_match_does_not_prove_shared_backing(self):
        rows = [dict(format=name, width=w, pitch=5888, bytes=11304960,
                     reader_ok=True, correct=True, gpu_matches=8, cpu_matches=8, rounds=8,
                     imports=2, dirty_marks=8, shared=True)
                for name, w in (("RGBA", 1440), ("RGhA", 720), ("LA08", 2846), ("LA08", 2848), ("LA08", 2880))]
        with tempfile.TemporaryDirectory() as tmp, patch.object(gate.cts, "build", return_value="handoff"), \
                patch.object(gate.sp, "run") as run:
            def result():
                raw = json.dumps(dict(status="observed", cases=rows))
                run.return_value = subprocess.CompletedProcess([], 0, raw, "")
                return gate.surface_handoff(Path(tmp))[0]
            self.assertEqual(result(), "PASS")
            rows[-1]["imports"] = 1
            self.assertEqual(result(), "UNVERIFIED")
            rows[-1]["gpu_matches"] = 7
            self.assertEqual(result(), "FAIL")
            rows.pop()
            self.assertEqual(result(), "UNVERIFIED")

    def test_live_uma_requires_full_workload_and_readback(self):
        values = dict(glass9_Gpix_s=2, surface_roundtrip_us=50, vec4_GBs=40,
                      verified_values=8<<20, elements=1<<20, repetitions=3, verified_surface_pixels=512**2)
        with patch.object(gate.sp, "run", return_value=subprocess.CompletedProcess(
                [], 0, json.dumps(values), "")) as run:
            self.assertEqual(gate.benchmark(Path("."), gate.PROBES[2])[0], "UNVERIFIED")
            self.assertNotIn("--quick", run.call_args.args[0])
            self.assertEqual(gate.benchmark(Path("."), gate.PROBES[2], quick=True)[0], "PASS")
            self.assertIn("--quick", run.call_args.args[0])

    def test_kernel(self):
        a, b = telemetry(1), telemetry(2)
        self.assertEqual(gate.kernel(a,b)[0], "PASS")
        for key, old, new in [(0,"phase_miss=10","phase_miss=11"), (7,"3","4"),
                              (4,"1990","1989"), (2,"bins=2,0,0,0,0,0,0,0,0,0,0","bins=1,0,0,0,0,0,0,0,0,0,1")]:
            k = gate.KEYS[key]
            self.assertEqual(gate.kernel(a,dict(b, **{k:b[k].replace(old,new)}))[0], "FAIL")
        for k in gate.KEYS:
            if k != gate.KEYS[4]:
                self.assertEqual(gate.kernel(a, {x:y for x,y in b.items() if x!=k})[0], "UNVERIFIED")
        self.assertEqual(gate.kernel(b,a)[0], "UNVERIFIED")
        self.assertEqual(gate.kernel(a,a)[0], "UNVERIFIED")

    def test_timing(self):
        frames = [[i,j,i*2.25,i*2.25+(j+1)/120] for i in range(6) for j in range(240)]
        data = dict(scale=2, submitted=len(frames), frames=frames)
        self.assertEqual(gate.client(data)["all"]["missed"],0)
        frames[0][-1]=0
        self.assertEqual(gate.client(data)["first"]["missed"],1)
        self.assertEqual(gate.client(data)["steady"]["missed"],0)
        self.assertEqual([gate.grade(x) for x in (None,5,5.01)],["UNVERIFIED","PASS","FAIL"])

    def test_trace(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            (root/"frames.xml").write_text(
                '<node><schema name="hitches-frame-lifetimes"><col><mnemonic>start</mnemonic></col></schema>'
                '<row><start-time>0</start-time></row><row><start-time>13200000000</start-time></row></node>')
            (root/"hitches.xml").write_text(
                '<node><schema name="hitches">'+''.join(f'<col><mnemonic>{k}</mnemonic></col>'
                for k in ("process","duration","narrative-description"))+'</schema>'
                '<row><process id="1" fmt="probe (12)"/><duration id="2">30000000</duration>'
                '<string id="3">GPU</string></row><row><process ref="1"/><duration ref="2"/>'
                '<string ref="3"/></row></node>')
            self.assertEqual(gate.trace_result(root,12,2)["hitch_ms_s"],5)
            with self.assertRaises(ValueError):
                gate.trace_result(root,12,1440)

    def test_empty_instruments_table_cannot_erase_client_hitches(self):
        frames = [[i, j, i*2.25, i*2.25+(j+3)/120] for i in range(6) for j in range(240)]
        data = dict(scale=2, submitted=len(frames), frames=frames,
                    clock="CACurrentMediaTime", display_sync_enabled=True)
        trace = dict(count=0, hitch_ms_s=0)
        stats = gate.client(data)
        self.assertEqual(stats["cadence"]["missed"], 0)
        self.assertAlmostEqual(stats["start_to_first_ms"][0], 25)
        self.assertEqual(gate.presentation_verdict(data, stats)[0], "UNVERIFIED")
        data["visibility"] = dict(checks=12, awake_unlocked=12, maximum_hz=120,
                                  draws=len(frames), visible=len(frames))
        self.assertEqual(gate.presentation_verdict(data, stats)[0], "PASS")
        self.assertEqual(gate.hitch_verdict(data, stats, trace)[0], "PASS")
        frames[15][-1] = 0
        stats = gate.client(data)
        self.assertEqual(gate.presentation_verdict(data, stats)[0], "FAIL")
        self.assertEqual(gate.hitch_verdict(data, stats, trace)[0], "UNVERIFIED")
        self.assertEqual(gate.hitch_verdict(data, stats, dict(count=2, hitch_ms_s=20))[0], "FAIL")
        for key, value in (("awake_unlocked", 11), ("draws", 1), ("visible", 0), ("maximum_hz", 60)):
            obscured = dict(data, visibility=dict(data["visibility"], **{key: value}))
            self.assertEqual(gate.presentation_verdict(obscured, stats)[0], "UNVERIFIED")

    def test_cts_verdict_honesty(self):
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="observed_auto", cts_v_required=[]))[0], "PASS")
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="observed_auto", cts_v_required=["soak"]))[0], "UNVERIFIED")
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="enumeration_only", values=["FHD Camera"]))[0], "UNVERIFIED")
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="unverified"))[0], "UNVERIFIED")
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="failed", reason="boom"))[0], "FAIL")
        self.assertEqual(gate.cts_verdict(None)[0], "UNVERIFIED")
