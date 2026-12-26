"""Evidence boundaries for the read-only six-ruler command."""
from argparse import Namespace
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "perf-suite")]
from hacktion_lib import scorecard as card


class ScorecardTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        media = patch.object(card.hardware, "MEDIA_BASELINE", self.root / "mtl-media-baseline.json")
        media.start()
        self.addCleanup(media.stop)

    def test_empty_legacy_and_unknown_evidence(self):
        data = card.build_scorecard({})
        self.assertEqual(len(data["rulers"]), 6)
        self.assertFalse(data["signoff"])
        self.assertIsNone(data["apple_silicon_reference"])
        for row in data["rulers"].values():
            self.assertEqual(set(row), {"live_verified", "merged_pending_reboot", "gap_vs_apple_silicon"})
            self.assertEqual(row["live_verified"], {})
            self.assertTrue(row["gap_vs_apple_silicon"])
        self.assertNotIn("21/21", card.compact(data))
        self.assertIn("未测", card.compact(data))
        old = card.build_scorecard({"debug.intelxefb_panel_snapshot": "bpc=8 psr=0 fbc=0",
                                    "debug.nmxaccel_vbl_due": "400", "debug.nmxaccel_vbl_miss": "0",
                                    "debug.flmhpm.smc": "pkg_temp=52 fans=0/0", "debug.hc_stat": None})
        g = old["rulers"]["graphics"]["live_verified"]
        self.assertEqual(g["panel"]["bpc"], 8)
        self.assertNotIn("bpc10_active", g["panel"])
        self.assertEqual(g["timing"]["vbl_miss"], 0)
        self.assertNotIn("vbl_miss_pct", g["timing"])
        self.assertNotIn("smc", old["rulers"]["power"]["live_verified"])
        self.assertNotIn("media", old["recorded"])

    def test_real_zeroes_staleness_and_scope(self):
        source = {
            "debug.intelxefb_pacing": "period 8333346 ns (119.999 Hz)",
            "debug.intelxefb_tile4_stats": "dpt_enabled=1 underruns=0",
            "debug.nmxaccel_retire_stats": "armed=17 retired_live=17 retired_late=0",
            "debug.intelxefb_psr_stats": "psr2_ready=1 psr2_active=0",
            "debug.intelxefb_hdr_stats": "ready=1 active=0",
            "debug.flmhpm.smc": "vsmc=1 fan0=0 fan0_state=valid fan0_age_ms=2000 "
                                "fan1=3000 fan1_state=valid fan1_age_ms=2001",
            "debug.flmhpm.idle_diag": "pc2=4 pc3=0 boot[0]=ms:4:pc2=99:on=1:resc=0",
            "debug.intelxe.idle_diag": "up=1 suspended=0 rc6_raw=1 rc6_valid=1 rc6=0 mc6_valid=0 mc6=1",
            "debug.hc_boost": "0", "debug.hc_mode": "4", "hw.perflevel0.name": "Performance",
            "hw.perflevel0.logicalcpu": "8", "debug.flmhpm.kbd": "hid_attached=1 hid_bad_report=0",
            "debug.intelxe.disp_boost_stats": "steps 1/2/3 ineffective 7 held 900 hold_left_ms 0",
        }
        data = card.build_scorecard(source, interfaces=12)
        live = {k: v["live_verified"] for k, v in data["rulers"].items()}
        self.assertEqual(live["graphics"]["scan_hz"], 119.999)
        self.assertEqual(live["graphics"]["boost"]["held"], 900)
        self.assertEqual(live["graphics"]["retirement"]["retired_late"], 0)
        self.assertEqual(live["compute"]["hdr"], {"ready": 1, "active": 0})
        self.assertEqual(live["power"]["package_ticks"], {"pc2": 4, "pc3": 0})
        self.assertEqual(live["power"]["smc"], {"fan0": 0})
        self.assertNotIn("mc6", live["power"]["gpu_idle"])
        self.assertEqual(live["cpu"]["hc_boost"], 0)
        self.assertEqual(live["input"]["keyboard"]["hid_bad_report"], 0)
        self.assertEqual(live["io"], {"interfaces_including_virtual": 12})
        self.assertIn("PSR2", card.compact(data))

    def test_only_sysctl_commands_even_when_wifi_is_missing(self):
        calls = []

        def read(cmd, **kw):
            calls.append(cmd)
            self.assertEqual(cmd[0], "sysctl")
            self.assertNotIn("sudo", cmd)
            self.assertFalse(any("=" in arg for arg in cmd))
            if "-bn" in cmd:
                raise subprocess.CalledProcessError(1, cmd)
            return subprocess.CompletedProcess(cmd, 0, "kern.osversion: 25G342\ndebug.hc_boost: 0\n", "")

        with patch.object(subprocess, "run", read), patch("hacktion_lib.counters.collect_counters",
                                                         side_effect=AssertionError("privileged collector")):
            output = io.StringIO()
            with patch.object(sys, "argv", ["scorecard", "--json"]), contextlib.redirect_stdout(output):
                card.main()
            data = json.loads(output.getvalue())
        self.assertEqual(data["build"], "25G342")
        self.assertEqual(len(calls), 2)
        self.assertEqual(data["rulers"]["io"]["live_verified"], {})
        self.assertIn("未提权", card.compact(data))

    def test_recorded_hardware_is_not_current_telemetry(self):
        media = dict(captured="2026-01-01", device="8086:7D55", build="previous", status="failed",
                     decode=dict(matched=1, frames=2, variants=["hevc"]),
                     encode={"av1-vbr": dict(frames=3, submitted=4, rate_status=-1),
                             "hevc-vbr": dict(kbps=21, target_kbps=5), "h264-vbr": dict(kbps=8)})
        card.hardware.MEDIA_BASELINE.write_text(json.dumps(media))
        report = self.root / "pixel.json"
        report.write_text(json.dumps(dict(passed=20, failed=[{"case": 2}])))
        with patch.object(card, "_sysctl_batch", return_value={}), patch.object(card, "interface_count", return_value=None):
            data = card.collect(Namespace(pixel=report))
        self.assertEqual(data["recorded"]["media"]["status"], "failed")
        self.assertEqual(data["recorded"]["media"]["build"], "previous")
        self.assertIn("硬解覆盖 1/7", card.compact(data))
        self.assertEqual(data["rulers"]["compute"]["live_verified"], {})
        self.assertIn("20/21", card.compact(data))
        self.assertNotIn("21/21", card.compact(data))
        card.hardware.MEDIA_BASELINE.write_text('{"decode":{}}')
        self.assertNotIn("media", card.build_scorecard({})["recorded"])
        report.write_text('{"passed":21,"failed":[1]}')
        with self.assertRaises(ValueError):
            card.archive("pixel", report)

    def test_cold_evidence_requires_independent_verified_rows(self):
        trial = dict(workload="metal", arm="B", pid=1, first_frame_ms=20.0, libLLVM_mapped=True,
                     pixel_sha256="f"*64)
        doc = dict(schema=1, metric="main_to_gpu_completion_ms", trials=[trial], summary={"libLLVM_mapped": 0})
        self.assertEqual(card.cold_record(doc)["arms"]["B"]["llvm_mapped"], 1)
        for change in ({"pid":1}, {"error":"timeout"}, {"pixel_sha256":"e"*64},
                       {"libLLVM_mapped":None}, {"first_frame_ms":float("nan")}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                doc["trials"] = [trial, {**trial, "pid":2, **change}]
                card.cold_record(doc)

    def test_coexist_uses_loaded_metrics_and_rejects_synthetic_input(self):
        path = self.root / "coexist.json"
        base = dict(ui_p_ratio=1, bg_p_ratio=0, jitter_p99_us=12, late=0, overloads=0, ipc_p99_us=10)
        doc = dict(mixed_criticality=dict(score=1, baseline=base, loaded=dict(base, bg_p_ratio=.5, late=2)))
        path.write_text(json.dumps(doc))
        saved = card.archive("coexist", path)
        self.assertAlmostEqual(saved["score"], .9)
        self.assertFalse(saved["checks"]["late"])
        self.assertEqual(saved["status"], "failed")
        text = card.compact(card.build_scorecard({}, records={"coexist":saved}))
        self.assertIn("未通过", text)
        doc["mixed_criticality"]["loaded"]["synthetic"] = True
        path.write_text(json.dumps(doc))
        with self.assertRaises(ValueError):
            card.archive("coexist", path)

    def test_locked_completion_is_not_visible_presentation(self):
        path = self.root / "pacing.json"
        path.write_text(json.dumps(dict(schema=1, samples=[dict(workload="scroll",
            system=dict(screen_locked=[True]), client=dict(shown=0, submitted=30, gpu_completed=30, discarded=30))])))
        data = card.build_scorecard({}, records={"pacing": card.archive("pacing", path)})
        self.assertEqual(data["recorded"]["pacing"]["shown"], 0)
        self.assertIn(card.LOCKED, data["rulers"]["graphics"]["gap_vs_apple_silicon"])
        self.assertFalse(data["signoff"])
        self.assertIn("30/30/0/30", card.compact(data))
        invalid = json.loads(path.read_text())
        invalid["samples"][0]["client"]["shown"] = 1
        path.write_text(json.dumps(invalid))
        with self.assertRaises(ValueError):
            card.archive("pacing", path)


if __name__ == "__main__":
    unittest.main()
