"""Exercise both kext schemas and the read-only status and gate consumers."""
from contextlib import ExitStack, redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "perf-suite")]
from hacktion_lib import status
import hardware_snapshot as hw
import native_mac_gate as gate


def sample():
    return {
        hw.POOL: "uma_discrete=1 desc_allocs=28 desc_frees=23 desc_active_bytes=110755840 "
                 "active_bytes=110755840 cached_bytes=0 hits=0 misses=0",
        hw.RETIRE: "armed=123 retired_live=120 retired_late=2 retired_abandoned=1 "
                   "distinct_sids_recent=3 same_sid_consecutive=4 stale_cookie_ignored=2",
        hw.IDLE: "uptime_ms=5001 pc2=4294967297 pc3=44 pc6=33 pc7=22 pc8=11 pc9=1 pc10=0 "
                 "hwp_on=1 seen_cpus=2 advancing_cc67_cpus=1 stale_cpus=1 e2_lim=8 epoch=2\n"
                 "boot[0]=ms:850:pc2=0:on=0:resc=0 boot[1]=ms:1500:pc2=91:on=1:resc=15:d=91 boot[2]=na\n"
                 "c0:789/654@7ms c13:789/654@1050ms",
        hw.CST: "cpu=1 e2=0x74008008(lim=8 lock=1 c1d=1) pc2=20 pc7=9 pc9=4",
        hw.GPU: "up=1 suspended=0 fw_gt=0 fw_media=1 fw_gtonly=0 rc6_raw=0x0100 mc6_raw=0x000002 "
                "rc6=1 mc6=0 rc6_valid=1 mc6_valid=1",
        hw.PANEL: "psr=0 psr2=0 psr_active=0 fbc=0 dmc_loaded=0 dmc_ver=2.21",
        hw.PSR: "enabled=1 active=1 psr2_ready=1 requested=2 psr2_active=1 vrr_on=0 "
                "timeouts=0 aux_failures=0 reason=ok",
        hw.DMC: "enabled=1 loaded=1 ver=2.23 loads=2 failures=0 dc_requested=6 "
                "dc_state_en=00000002 dc_failures=0 reason=ok",
    }


class StatusTelemetry(unittest.TestCase):
    def test_windowserver_identity_needs_an_exact_mapping(self):
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory)/"NVMTLDriver"
            driver.touch()
            icd = Path(directory)/"libvulkan_intel.dylib"
            icd.touch()
            stat = driver.stat()
            for delta, expected in ((0, False), (1, True)):
                data = f"p204\nftxt\nD{stat.st_dev:#x}\ni{stat.st_ino+delta}\nn{driver}\n"
                data += f"ftxt\nD{stat.st_dev:#x}\ni{icd.stat().st_ino+1}\nn{icd}\n"
                with patch.object(status, "_capture", side_effect=[(0, "204"), (1, ""), (0, data)]) as run:
                    result = status._windowserver_images([driver, icd])
                    name, drift = result[driver]
                self.assertTrue(result[icd][1])
                self.assertEqual(drift, expected)
                self.assertTrue(name.startswith("vnode-mismatch" if expected else "verified-vnode"))
                self.assertEqual(run.call_args.args[0][:2], ["/usr/bin/sudo", "-n"])

    def test_stack_identity_requires_both_kexts_and_matching_windowserver_image(self):
        uid = "11223344-5566-7788-99AA-BBCCDDEEFF00"
        def identity(*names, image="unverified (mapping not found)", drift=False):
            def mapped(paths):
                return {p: (image, drift) if p.name == "XeMTLDriver" else ("disk-missing", False) for p in paths}
            with patch.object(status, "_loaded_kexts_fast", return_value=dict.fromkeys(names, ("1", uid))), \
                 patch.object(status, "_disk_uuid", return_value=uid), patch.object(status, "_windowserver_images", mapped):
                report = status.graphics_identity(status._collect_driver_uuids())
            self.assertFalse(report["signoff"])
            return report["state"]
        pair = ("XeGraphics", "XeFramebuffer")
        self.assertEqual(identity(), "installed_only")
        self.assertEqual(identity("IntelXe"), "legacy")
        self.assertEqual(identity(*pair), "native_partial")
        self.assertEqual(identity(*pair, image="unverified (lsof restricted without root)"), "native_partial")
        self.assertEqual(identity(*pair, image="vnode-mismatch", drift=True), "native_partial")
        self.assertEqual(identity(*pair, image="verified-vnode (1:1)"), "native_mapped")
        self.assertEqual(identity(*pair, "NMXAccel", image="verified-vnode (1:1)"), "mixed")
        self.assertEqual(status.graphics_identity([])["state"], "unverified")

    def test_framebuffer_source_and_legacy_fallback(self):
        import plistlib
        xml = plistlib.dumps([{"IOFBCurrentPixelCount": 100}]).decode()
        with patch.object(status, "_capture", return_value=(0, xml)) as capture:
            self.assertEqual(status._fb_ioreg_props()["service"], "XeFramebuffer")
            self.assertEqual(capture.call_count, 1)
        with patch.object(status, "_capture", side_effect=[(1, ""), (0, xml)]):
            self.assertEqual(status._fb_ioreg_props()["service"], "IntelXeFramebuffer")

    def test_one_batch_preserves_multiline_and_raw_zero(self):
        raw = "\n".join(f"{k}: {v}" for k, v in sample().items())
        with patch.object(status, "_capture", return_value=(0, raw)) as capture:
            data = status.collect_telemetry()
        capture.assert_called_once_with(["sysctl", "-i", *hw.KEYS], timeout=5)
        self.assertEqual(data["missing"], [])
        self.assertEqual(data["vram_pool"]["desc_active_bytes"], 110755840)
        self.assertEqual(data["vram_pool"]["desc_allocs"], 28)
        self.assertEqual(data["vram_pool"]["hits"], 0)
        self.assertEqual(data["flip_retirement"]["retired_late"], 2)
        self.assertEqual(data["flip_retirement"]["distinct_sids_recent"], 3)
        cpu = data["cpu_idle"]
        self.assertEqual(cpu["pkg"]["pc2"], 4294967297)
        self.assertEqual(cpu["pkg"]["pc7"], 22)
        self.assertEqual(cpu["boot_pc2"]["1"]["delta"], 91)
        self.assertIsNone(cpu["boot_pc2"]["2"])
        self.assertEqual(cpu["cores"][13]["age_ms"], 1050)
        self.assertEqual(cpu["advancing_cc67_cpus"], 1)
        self.assertEqual(data["gpu_idle"]["counters"], {"rc6": 256, "mc6": 2})
        self.assertEqual(data["gpu_idle"]["mc6"], 0)
        self.assertEqual(data["gpu_idle"]["forcewake"]["fw_media"], 1)
        self.assertEqual(data["psr"]["psr2_active"], 1)
        self.assertEqual(data["dmc"]["loaded"], 1)
        self.assertEqual(data["dmc"]["ver"], "2.23")
        self.assertEqual(data["dmc"]["dc_state_en"], "00000002")
        text = "\n".join(hw.summary_lines(data))
        for field in ("uma_discrete=1", "hits=0 misses=0", "retired_live=120", "fw_gt=0",
                      "pc10=0", "rc6=1 mc6=0", "dc_state_en=00000002", "VideoToolbox recorded"):
            self.assertIn(field, text)

    def test_legacy_kext_fallback_does_not_fabricate_new_fields(self):
        data = hw.telemetry({
            hw.CST: sample()[hw.CST], hw.PANEL: sample()[hw.PANEL],
            hw.POOL: "active_bytes=8192 cached_bytes=8192 hits=12 misses=3",
        })
        self.assertEqual(data["vram_pool"]["hits"], 12)
        self.assertIsNone(data["vram_pool"]["desc_active_bytes"])
        self.assertIsNone(data["vram_pool"]["uma_discrete"])
        self.assertIsNone(data["flip_retirement"]["armed"])
        self.assertEqual(data["cpu_idle"]["pkg"]["pc7"], 9)
        self.assertEqual(data["dmc"]["ver"], "2.21")
        self.assertEqual(data["psr"]["enabled"], 0)
        self.assertIsNone(data["psr"]["psr2_ready"])
        self.assertIsNone(data["dmc"]["dc_state_en"])
        self.assertIn(hw.GPU, data["missing"])
        self.assertIn("armed=n/a", "\n".join(hw.summary_lines(data)))
        pre_epoch = sample()[hw.IDLE].split(" pc7=")[0] + "\nboot[0]=ms:85:pc2=2:on=1:resc=4"
        cpu = hw.parse_flmh(pre_epoch, sample()[hw.CST])
        self.assertEqual(cpu["pkg"]["pc2"], 4294967297)
        self.assertEqual(cpu["pkg"]["pc9"], 4)
        self.assertIsNone(cpu["epoch"])

    def test_duplicates_sentinels_and_partial_reads(self):
        raw = sample()
        raw[hw.POOL] += " hits=500"
        raw[hw.RETIRE] = "armed=-1 retired_late=18446744073709551615 retired_live=no"
        raw[hw.IDLE] += " c13:0/0@0ms boot[0]=na"
        raw[hw.GPU] = raw[hw.GPU].replace("0x0100", "0xffffffff").replace("mc6_valid=1", "mc6_valid=0")
        raw[hw.DMC] = "dc_state_en=ffffffff loaded=0"
        data = hw.telemetry(raw)
        self.assertIsNone(data["vram_pool"]["hits"])
        self.assertTrue(all(v is None for v in data["flip_retirement"].values()))
        self.assertIsNone(data["cpu_idle"]["cores"][13])
        self.assertIsNone(data["cpu_idle"]["boot_pc2"]["0"])
        self.assertIsNone(data["dmc"]["dc_state_en"])
        for key in ("rc6", "mc6"):
            self.assertIsNone(data["gpu_idle"][key])
            self.assertIsNone(data["gpu_idle"]["counters"][key])
        self.assertIsNone(hw.parse_gpu("up=1 suspended=1 fw_media=0")["forcewake"]["fw_media"])
        with patch.object(status, "_capture", return_value=(1, "")):
            self.assertEqual(status.collect_telemetry()["missing"], list(hw.KEYS))

    def test_status_collects_same_evidence_once(self):
        with ExitStack() as stack:
            for name, result in (("_capture", (0, "")), ("_git_summary", {}), ("_daemon_cpu", {}),
                                 ("_fb_ioreg_props", {}), ("_collect_driver_uuids", []),
                                 ("_fresh_smc", ("vsmc=1 age_ms=3", {}))):
                stack.enter_context(patch.object(status, name, return_value=result))
            batch = stack.enter_context(patch.object(status, "_sysctl_batch", return_value=sample()))
            data = status.collect_status()
        batch.assert_called_once_with(status._STATUS_SYSCTL_KEYS)
        self.assertTrue(set(hw.KEYS) <= set(status._STATUS_SYSCTL_KEYS))
        self.assertEqual(data["telemetry"], hw.telemetry(sample()))
        self.assertEqual(data["cpu_power"]["smc_domains"]["p_pkg"]["status"], "unverified")
        baseline = data["telemetry"]["videotoolbox_baseline"]
        self.assertEqual(baseline, json.loads(hw.MEDIA_BASELINE.read_text()))
        self.assertIn("direct H.264", hw._media_line(baseline))
        self.assertIn(str(baseline["encode"]["hevc-cbr"]["kbps"]), hw._media_line(baseline))

    def test_missing_or_invalid_archive_does_not_break_live_status(self):
        for raw in ("?", "{}", '{"device":"8086:7D55","encode":{}}'):
            with patch.object(Path, "read_text", return_value=raw):
                snap = hw.telemetry(sample())
            self.assertIsNone(snap["videotoolbox_baseline"])
            self.assertIn("baseline unavailable", list(hw.summary_lines(snap))[-1])
            self.assertEqual(snap["gpu_idle"]["rc6"], 1)

    def test_gate_reports_snapshot_outside_scoring(self):
        good = ("PASS", {})
        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            stack.enter_context(patch.object(gate.tempfile, "mkdtemp", return_value=directory))
            stack.enter_context(patch.object(gate, "_build_gate_probes", return_value=({}, {})))
            stack.enter_context(patch.object(gate.cts, "collect", return_value={}))
            stack.enter_context(patch.object(status, "_loaded_kexts_fast",
                                             return_value={"FLMHPlatform": ("1.0.0", "test")}))
            stack.enter_context(patch.object(gate, "audit_logs_combined", return_value=(good, good)))
            stack.enter_context(patch.object(gate, "sysctl", side_effect=["48", "128", "1"]))
            for name in ("processes", "display", "hid", "drift", "smc", "cts_verdict", "wifi_telemetry",
                         "benchmark", "schedule", "properties", "pacing"):
                stack.enter_context(patch.object(gate, name, return_value=good))
            stack.enter_context(patch.object(gate, "collect_telemetry", return_value=hw.telemetry(sample())))
            stack.enter_context(patch.object(gate.sp, "run", side_effect=AssertionError("unexpected probe")))
            with redirect_stdout(io.StringIO()) as out:
                self.assertEqual(gate.live(fast=True), 1)
            report = json.loads((Path(directory) / "report.json").read_text())
            self.assertIn("diagnostic UMA", out.getvalue())
            self.assertEqual(report["telemetry"]["videotoolbox_baseline"], hw.recorded_media())
            self.assertEqual(report["status"], "UNVERIFIED")
            self.assertEqual(len(report["dimensions"]), 8)
            self.assertEqual(report["dimensions"][2]["checks"]["VideoToolbox"]["status"], "PASS")
