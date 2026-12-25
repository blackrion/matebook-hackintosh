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


MANUAL_KEYS = (
    "mps", "vision", "vt_encode", "vt_decode", "cold_start",
    "gestures", "keyboard", "camera",
    "wifi", "bluetooth", "nvme", "usb_c", "thunderbolt",
    "idle", "thermal", "wake",
)


class SystemCTS(unittest.TestCase):
    def test_compile(self):
        self.assertEqual(manifest.source_path("compute").name, "mps_vision_probe.m")
        self.assertEqual(manifest.source_path("video").name, "vt_roundtrip.m")
        with tempfile.TemporaryDirectory() as tmp:
            self.assertTrue(cts.build("compute", tmp).is_file())
            self.assertTrue(cts.build("video", tmp).is_file())

    def test_structured_signoff_and_manual_boolean_rejection(self):
        result = evaluate(sample())
        self.assertTrue(result["signoff"])
        self.assertTrue(result["apple_verified"])
        self.assertEqual(result["evidence_mode"], "structured")
        for key in MANUAL_KEYS:
            self.assertEqual(result["evidence_modes"][key], "observed_auto")

        # Pure manual booleans without automated system_cts MUST remain UNVERIFIED and reject signoff.
        manual = sample()
        del manual["system_cts"]
        manual.update(dict.fromkeys(MANUAL_KEYS, True))
        rejected = evaluate(manual)
        self.assertFalse(rejected["signoff"])
        self.assertEqual(rejected["status"], "UNVERIFIED")
        self.assertEqual(rejected["evidence_mode"], "declared_boolean_rejected")
        for key in MANUAL_KEYS:
            self.assertEqual(rejected["evidence_modes"][key], "declared_boolean_rejected")

        # Even partial automated evidence + manual booleans for remaining fields MUST stay UNVERIFIED.
        partial = dict(manual, system_cts={"compute": observed()})
        part_res = evaluate(partial)
        self.assertFalse(part_res["signoff"])
        self.assertEqual(part_res["status"], "UNVERIFIED")
        self.assertEqual(part_res["evidence_mode"], "declared_boolean_rejected")

        # Explicit False boolean MUST surface as FAIL (never downgraded to UNVERIFIED).
        failed = dict(sample(), camera=False)
        fail_res = evaluate(failed)
        self.assertFalse(fail_res["signoff"])
        self.assertEqual(fail_res["status"], "FAIL")
        self.assertEqual(fail_res["evidence_modes"]["camera"], "declared_boolean_failed")

    def test_compute_and_video_automated_checks(self):
        data = sample()
        data["system_cts"]["compute"] = observed()
        self.assertTrue(evaluate(data)["signoff"])
        data["system_cts"]["compute"]["vision"]["distance"] = .1
        self.assertEqual(evaluate(data)["status"], "FAIL")

        data = sample()
        data["system_cts"]["video"]["hardware_encode"] = False
        self.assertEqual(evaluate(data)["status"], "FAIL")
        data = sample()
        data["system_cts"]["video"]["startup_to_first_frame_ms"] = 10.0
        self.assertEqual(evaluate(data)["status"], "FAIL")
        data = sample()
        data["system_cts"]["video"]["evidence_mode"] = "unverified"
        data["vt_encode"] = data["vt_decode"] = data["cold_start"] = True
        res = evaluate(data)
        self.assertEqual(res["status"], "UNVERIFIED")
        self.assertFalse(res["signoff"])

    def test_partial_never_overrides_gate(self):
        for key in ("network", "storage", "peripherals", "power_thermal", "compute", "video"):
            for value in (None, {}, cts.enumeration(["device"]), cts.enumeration([]),
                          dict(evidence_mode="observed_auto", cts_v_required=["soak"])):
                with self.subTest(key=key, value=value):
                    d = sample()
                    d["system_cts"][key] = value
                    d.update(dict.fromkeys(MANUAL_KEYS, True))
                    res = evaluate(d)
                    self.assertEqual(res["status"], "UNVERIFIED")
                    self.assertFalse(res["signoff"])
            d = sample()
            d["system_cts"][key] = dict(evidence_mode="failed")
            self.assertEqual(evaluate(d)["status"], "FAIL")

    def test_automated_collectors_traceability_and_semantics(self):
        # 1. Camera UVC collector
        uvc_raw = (
            '+-o FHD Camera@14500000  <class IOUSBHostDevice, id 0x1, registered, active>\n'
            '  |   "USB Product Name" = "FHD Camera"\n'
            '  |   "idVendor" = 12919\n'
            '  |   "idProduct" = 160\n'
            '  +-o FHD Camera@0  <class IOUSBHostInterface, id 0x2>\n'
            '  |   "bInterfaceClass" = 14\n'
            '  |   "bInterfaceSubClass" = 1\n'
            '  | +-o UVCAssistant@14500000  <class AppleUSBHostFrameworkInterfaceClient>\n'
            '  +-o IOUSBHostInterface@1  <class IOUSBHostInterface, id 0x3>\n'
            '      "bInterfaceClass" = 14\n'
            '      "bInterfaceSubClass" = 2\n'
            '    +-o UVCAssistant@14500000  <class AppleUSBHostFrameworkInterfaceClient>\n'
        )
        cam = cts.camera(uvc_raw=uvc_raw)
        self.assertEqual(cam["collector"], "system_cts_probe.camera")
        self.assertEqual(cam["evidence_mode"], "enumeration_only")
        self.assertEqual(cam["values"], ["FHD Camera"])
        self.assertTrue(cam["devices"][0]["uvc_control"] and cam["devices"][0]["uvc_streaming"])
        self.assertTrue(cam["devices"][0]["uvc_assistant"])
        self.assertTrue(cam["cts_v_required"])

        # 2. Trackpad gestures collector
        mt_raw = (
            '+-o AppleMultitouchTrackpadHIDEventDriver  <class AppleMultitouchTrackpadHIDEventDriver, id 0x1>\n'
            '  "MTHIDDevice"=Yes,"MT Built-In"=Yes,"HIDPointerReportRate"=120,'
            '"TrackpadFourFingerGestures"=Yes,"TrackpadThreeFingerDrag"=Yes,'
            '"TrackpadMomentumScroll"=Yes,"ForceSupported"=Yes\n'
        )
        gest = cts.gestures(mt_raw=mt_raw)
        self.assertEqual(gest["collector"], "system_cts_probe.gestures")
        self.assertEqual(gest["evidence_mode"], "enumeration_only")
        self.assertTrue(gest["mt_hid_device"] and gest["four_finger_gestures"])
        self.assertEqual(gest["report_rate_hz"], 120)
        self.assertTrue(gest["cts_v_required"])

        # 3. Wi-Fi + RSSI collector
        cw = dict(present=True, name="en0", power=True, rssi=-51, rate=1441, phy=6, ch_num=44, ch_band=2, ch_width=4)
        w = cts.wifi(cw)
        r = cts.rssi(cw)
        self.assertEqual(w["collector"], "system_cts_probe.wifi")
        self.assertEqual(w["evidence_mode"], "enumeration_only")
        self.assertTrue(w["connected"])
        self.assertEqual(w["rate_mbps"], 1441)
        self.assertEqual(r["collector"], "system_cts_probe.rssi")
        self.assertEqual(r["evidence_mode"], "observed_auto")
        self.assertEqual(r["dbm"], -51)

        # 4. USB-C collector
        usbc_raw = (
            '+-o SS02@0d100000  <class AppleUSB30XHCIPort, id 0x1>\n'
            '    "UsbConnector" = 9\n'
            '+-o HS01@14100000  <class AppleUSB20XHCIPort, id 0x2>\n'
            '    "UsbConnector" = 9\n'
            '+-o HS05@14500000  <class AppleUSB20XHCIPort, id 0x3>\n'
            '    "UsbConnector" = 255\n'
        )
        with patch.object(cts, "command", return_value=usbc_raw):
            u = cts.usb_c()
        self.assertEqual(u["collector"], "system_cts_probe.usb_c")
        self.assertEqual(u["evidence_mode"], "enumeration_only")
        self.assertEqual(u["values"], ["SS02@0d100000", "HS01@14100000"])
        self.assertEqual(u["port_count"], 2)

        # 5. Sleep / wake collector
        stats_zero = "Sleep Count:0\nDark Wake Count:0\nUser Wake Count:0\n"
        root_dis = '  "SleepDisabled" = Yes\n  "Wake Type" = "UserActivity Assertion"\n'
        s0ix = '+-o S0ixStandby  <class S0ixStandby, id 0x1>\n  "LPIT status" = "ok"\n'
        w_unv = cts.wake(stats_raw=stats_zero, root_raw=root_dis, s0ix_raw=s0ix)
        self.assertEqual(w_unv["collector"], "system_cts_probe.wake")
        self.assertEqual(w_unv["evidence_mode"], "unverified")
        self.assertTrue(w_unv["sleep_disabled"])
        self.assertTrue(w_unv["s0ix_driver"])
        self.assertEqual(w_unv["lpit_status"], "ok")

        stats_ok = "Sleep Count:2\nDark Wake Count:0\nUser Wake Count:2\n"
        root_ok = '  "SleepDisabled" = No\n  "Wake Type" = "Lid Open"\n  "Wake Reason" = "LID0"\n'
        w_ok = cts.wake(stats_raw=stats_ok, root_raw=root_ok, s0ix_raw=s0ix)
        self.assertEqual(w_ok["evidence_mode"], "observed_auto")
        self.assertEqual(w_ok["cts_v_required"], [])
        self.assertEqual(w_ok["wake_reason"], "LID0")

        # SleepDisabled=Yes MUST still keep wake unverified even if Sleep Count >= 1.
        w_dis = cts.wake(stats_raw=stats_ok, root_raw=root_dis, s0ix_raw=s0ix)
        self.assertEqual(w_dis["evidence_mode"], "unverified")

        # 6. VideoToolbox collector (mocked _run_vt)
        vt_good = dict(
            status="observed", bootstrap="metal-first", metal_device="Intel Arc Graphics",
            metal_init_ms=42.0, frames=24, encode_fps=219.4, decode_fps=518.6,
            first_frame_ms=132.1, startup_to_first_frame_ms=242.3,
            hardware_encode=True, hardware_decode=True,
        )
        with patch.object(cts, "build", return_value=Path("/tmp/fake-vt")), \
             patch.object(cts, "_run_vt", return_value=(0, vt_good)):
            v_ok = cts.video(quick=True)
        self.assertEqual(v_ok["collector"], "system_cts_probe.video")
        self.assertEqual(v_ok["evidence_mode"], "observed_auto")
        self.assertEqual(v_ok["cts_v_required"], [])

        with patch.object(cts, "build", return_value=Path("/tmp/fake-vt")), \
             patch.object(cts, "_run_vt", return_value=(0, dict(status="unverified", osstatus=-12908))):
            v_unv = cts.video(quick=True)
        self.assertEqual(v_unv["evidence_mode"], "unverified")

        with patch.object(cts, "build", return_value=Path("/tmp/fake-vt")), \
             patch.object(cts, "_run_vt", return_value=(0, dict(vt_good, hardware_encode=False))):
            v_fail = cts.collect(lambda: cts.video(quick=True))
        self.assertEqual(v_fail["evidence_mode"], "failed")

    def test_per_capability_invalid_observed_auto_fails(self):
        mutations = [
            ("camera", lambda s: s["peripherals"]["camera"].update(frames_captured=0)),
            ("gestures", lambda s: s["peripherals"]["gestures"].update(mt_hid_device=False)),
            ("wifi", lambda s: s["network"]["wifi"].update(rate_mbps=0)),
            ("usb_c", lambda s: s["peripherals"]["usb_c"].update(values=[])),
            ("wake", lambda s: s["power_thermal"]["wake"].update(sleep_count=0)),
            ("wake_dis", lambda s: s["power_thermal"]["wake"].update(sleep_disabled=True)),
        ]
        for label, mutate in mutations:
            with self.subTest(label=label):
                d = sample()
                mutate(d["system_cts"])
                res = evaluate(d)
                self.assertEqual(res["status"], "FAIL")
                self.assertFalse(res["signoff"])

    def test_missing_and_failed(self):
        for exc, mode in [(FileNotFoundError(), "unverified"), (OSError(), "failed"),
                          (subprocess.TimeoutExpired("probe", 1), "unverified")]:
            with patch.object(cts, "command", side_effect=exc):
                self.assertEqual(cts.collect(cts.wifi)["evidence_mode"], mode)
        with patch.object(cts, "profile", return_value=[{"Thunderbolt": "no_hardware"}]), \
             patch.object(cts, "storage", return_value={}), patch.object(cts, "command", return_value=""), \
             patch.object(cts, "compute", return_value=observed()), \
             patch.object(cts, "video", return_value=dict(evidence_mode="unverified")), \
             patch.object(cts, "power", return_value={}):
            data = cts.system_cts(True)
            self.assertEqual(data["peripherals"]["thunderbolt"]["evidence_mode"], "unverified")
            self.assertIn("gestures", data["peripherals"])
            self.assertIn("wake", data["power_thermal"])
            self.assertIn("video", data)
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
