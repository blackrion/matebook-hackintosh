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
import native_mac_gate as gate
from ui_smoothness_6layer import cts_capability_checks, evaluate
from test_suite import sample


def metrics():
    return dict(ui_p_ratio=.99, bg_p_ratio=.2, late=0, overloads=0,
                jitter_p99_us=25, ipc_p99_us=1000)


def observed():
    part = dict(status="observed", ms=1)
    return dict(evidence_mode="observed_auto", device="fixture", status="observed",
                matrix=dict(part, max_abs_error=0), blur=dict(part, peak=40, neighbor=20, sum=255),
                vision=dict(part, dimensions=768, distance=0, control_distance=1.0, rectangles=1))


MANUAL_KEYS = (
    "mps", "vision", "vt_encode", "vt_decode", "cold_start",
    "gestures", "keyboard", "camera",
    "wifi", "bluetooth", "nvme", "usb_c", "thunderbolt",
    "idle", "thermal", "wake",
)


class SystemCTS(unittest.TestCase):
    def test_export_requires_both_codecs_and_complete_content(self):
        def result(codec, samples, method="ready"):
            return subprocess.CompletedProcess([], 0, json.dumps(dict(codec=codec, method=method, matched_luma_samples=samples,
                status="observed", resolution=[1280,720], source="AVAssetWriter/AVAssetReader",
                frames=90, fps=30, hardware_encoder_required=True)), "")
        with patch.object(cts, "build", return_value="av_export"), patch.object(cts.subprocess, "run") as run:
            for second, expected in ((result("hvc1", 720), "observed_auto"), (result("avc1", 720), "failed"),
                                     (result("hvc1", 719), "failed")):
                run.side_effect = [result("avc1", 720), second, result("avc1", 720, "async"),
                                   result("hvc1", 720, "async")]
                self.assertEqual(cts.export_movies(quick=True)["evidence_mode"], expected)
            ready = [result("avc1", 720), result("hvc1", 720)]
            suspend = [result("avc1", 720, "async"), result("hvc1", 720, "async")]
            timeout = subprocess.TimeoutExpired("av_export", 12, stderr=b"append\n")
            run.side_effect = ready + [suspend[0], timeout] + suspend + ready + ready + suspend
            out = cts.export_movies()
            self.assertEqual(out["evidence_mode"], "failed")
            self.assertEqual(out["failed"], ["async/hevc/1"])
            self.assertEqual(out["samples"]["async"]["hevc"][0]["stage"], "append")
            self.assertEqual(len(out["samples"]["ready"]["hevc"]), 3)

    def test_compile(self):
        self.assertEqual(manifest.source_path("compute").name, "mps_vision_probe.m")
        self.assertEqual(manifest.source_path("video").name, "vt_roundtrip.m")
        with tempfile.TemporaryDirectory() as tmp:
            self.assertTrue(cts.build("compute", tmp).is_file())
            self.assertTrue(cts.build("video", tmp).is_file())

    def test_structured_signoff_and_manual_boolean_rejection(self):
        result = evaluate(sample())
        self.assertTrue(result["contract_passed"])
        self.assertTrue(result["apple_contract_passed"])
        self.assertFalse(result["signoff"])
        self.assertFalse(result["apple_verified"])
        self.assertEqual(result["evidence_mode"], "structured")
        for key in MANUAL_KEYS:
            self.assertEqual(result["evidence_modes"][key], "observed_auto")

        # Pure manual booleans without automated system_cts MUST remain UNVERIFIED and reject signoff.
        manual = sample()
        del manual["system_cts"]
        manual.update(dict.fromkeys(MANUAL_KEYS, True))
        rejected = evaluate(manual)
        self.assertFalse(rejected["contract_passed"])
        self.assertEqual(rejected["status"], "UNVERIFIED")
        self.assertEqual(rejected["evidence_mode"], "declared_boolean_rejected")
        for key in MANUAL_KEYS:
            self.assertEqual(rejected["evidence_modes"][key], "declared_boolean_rejected")

        # Even partial automated evidence + manual booleans for remaining fields MUST stay UNVERIFIED.
        partial = dict(manual, system_cts={"compute": observed()})
        part_res = evaluate(partial)
        self.assertFalse(part_res["contract_passed"])
        self.assertEqual(part_res["status"], "UNVERIFIED")
        self.assertEqual(part_res["evidence_mode"], "declared_boolean_rejected")

        # Explicit False boolean MUST surface as FAIL (never downgraded to UNVERIFIED).
        failed = dict(sample(), camera=False)
        fail_res = evaluate(failed)
        self.assertFalse(fail_res["contract_passed"])
        self.assertEqual(fail_res["status"], "FAIL")
        self.assertEqual(fail_res["evidence_modes"]["camera"], "declared_boolean_failed")

    def test_compute_and_video_automated_checks(self):
        data = sample()
        data["system_cts"]["compute"] = observed()
        self.assertTrue(evaluate(data)["contract_passed"])
        vision = data["system_cts"]["compute"]["vision"]
        vision["control_distance"] = 0
        self.assertEqual(evaluate(data)["status"], "FAIL")
        del vision["control_distance"]
        self.assertEqual(evaluate(data)["status"], "UNVERIFIED")
        vision["control_distance"] = 1.0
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
        self.assertFalse(res["contract_passed"])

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
                    self.assertFalse(res["contract_passed"])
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
        self.assertEqual(cts.wake(stats_ok, root_ok, s0ix)["evidence_mode"], "unverified")
        s0ix += ('  "Sleep count" = 2\n  "PCI-PM L1.2 last sleep" = "#2 D0 verified, CTL1/2 vs '
                 'post-write: SleepAction same, WakeAction same, restore: D0 restored"\n')
        w_ok = cts.wake(stats_raw=stats_ok, root_raw=root_ok, s0ix_raw=s0ix)
        self.assertEqual(w_ok["evidence_mode"], "observed_auto")
        self.assertEqual(w_ok["cts_v_required"], [])
        self.assertEqual(w_ok["wake_reason"], "LID0")
        self.assertEqual(gate.cts_verdict(w_ok)[0], "PASS")
        for raw, mode in [("", "unverified"), (s0ix.replace("= 2", "= 0"), "unverified"),
                          (s0ix.replace("#2", "#1"), "unverified"), (s0ix.replace("ok", "failed"), "failed")]:
            result = cts.wake(stats_ok, root_ok, raw)
            self.assertEqual(result["evidence_mode"], mode)
            self.assertEqual(gate.cts_verdict(dict(result, evidence_mode="observed_auto", cts_v_required=[]))[0],
                             "FAIL" if mode == "failed" else "UNVERIFIED")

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
        self.assertEqual(v_ok["status"], "observed")
        self.assertEqual(v_ok["evidence_mode"], "unverified")
        self.assertTrue(v_ok["cts_v_required"])
        self.assertEqual(gate.cts_verdict(v_ok)[0], "UNVERIFIED")

        with patch.object(cts, "build", return_value=Path("/tmp/fake-vt")), \
             patch.object(cts, "_run_vt", return_value=(0, dict(status="unverified", osstatus=-12908))):
            v_unv = cts.video(quick=True)
        self.assertEqual(v_unv["evidence_mode"], "failed")

        with patch.object(cts, "build", return_value=Path("/tmp/fake-vt")), \
             patch.object(cts, "_run_vt", return_value=(0, dict(vt_good, hardware_encode=False))):
            v_fail = cts.collect(lambda: cts.video(quick=True))
        self.assertEqual(v_fail["evidence_mode"], "failed")

    def test_direct_video_is_independent_of_metal_and_encoder_success(self):
        import plistlib
        exe = Path("/tmp/vt_roundtrip")
        vector = b"".join(b"\0\0\1" + bytes([n]) for n in (7, 8, 6, 5, 1))
        cold = dict(bootstrap="direct", status="observed", metal_init_ms=0, metal_device=None, hardware_decode=True)
        good = dict(cold, frames=24, encode_fps=50, decode_fps=60, first_frame_ms=1,
                    startup_to_first_frame_ms=2, hardware_encode=True)
        decoded = dict(cold, frames=1)
        for encoder, decoder, expected in (
                (good, decoded, "observed_auto"),
                (dict(good, osstatus=-12908), decoded, "failed"),
                (good, dict(decoded, osstatus=-12906), "failed"),
                (good, dict(decoded, metal_init_ms=2), "failed"),
                (good, dict(decoded, status="unverified"), "unverified")):
            results = [subprocess.CompletedProcess([], 0, json.dumps(row)) for row in (encoder, decoder)]
            with patch.object(cts, "build", return_value=exe), patch.object(Path, "read_bytes", return_value=vector), \
                 patch.object(cts.subprocess, "run", side_effect=results) as run:
                report = cts.video_direct()
            self.assertEqual(report["evidence_mode"], expected)
            self.assertFalse(report["signoff"])
            self.assertEqual([c.args[0] for c in run.call_args_list], [[exe, "--json"], [exe, "--decode-only"]])
            self.assertEqual(set(plistlib.loads(run.call_args.kwargs["input"])), {"sps", "pps", "frame"})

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
                self.assertFalse(res["contract_passed"])

    def test_storage_requires_device_and_smart(self):
        for devices, expected in [(None, "UNVERIFIED"), ([], "UNVERIFIED"), ([{}], "UNVERIFIED"),
                                  ([dict(device_model=" ", smart_status="Verified")], "UNVERIFIED"),
                                  ([dict(device_model="WD", smart_status="Failing")], "FAIL")]:
            with self.subTest(devices=devices):
                d = sample()
                storage = d["system_cts"]["storage"]
                if devices is None:
                    del storage["nvme"]
                else:
                    storage["nvme"]["values"] = devices
                result = evaluate(d)
                self.assertEqual(result["status"], expected)
                self.assertEqual(result["checks"]["probes"]["storage"]["status"], expected)
                self.assertFalse(result["signoff"])

    def test_reject_contradictory_telemetry(self):
        for group, key, changes in [
                ("network", "bluetooth", dict(values=["attrib_off"])),
                ("network", "bluetooth", dict(values=["attrib_on", "off"])),
                ("network", "wifi", dict(power_on=False)),
                ("network", "wifi", dict(connected=False)),
                ("network", "wifi", dict(values=[dict(status="spairport_status_off", rate_mbps=1441)])),
                ("network", "wifi", dict(rate_mbps=1)),
                ("network", "wifi", dict(rssi_dbm=-45)),
                ("network", "default_rssi", dict(dbm=0)),
                ("peripherals", "usb_c", dict(values=[None], port_count=0)),
                ("peripherals", "usb_c", dict(port_count=2)),
                ("peripherals", "usb_c", dict(ports=[dict(name="SS02@0d100000", connector_type=255)])),
                ("peripherals", "gestures", dict(rejected=1)),
                ("peripherals", "gestures", dict(effective_hz=0)),
                ("peripherals", "gestures", dict(reports=6, effective_hz=120)),
                ("peripherals", "gestures", dict(reports=6, effective_hz=120, rejected=1)),
                *(("peripherals", k, dict(values=[None])) for k in ("keyboard", "camera", "thunderbolt"))]:
            with self.subTest(key=key, changes=changes):
                d = sample()
                d["system_cts"][group][key].update(changes)
                self.assertEqual(evaluate(d)["status"], "FAIL")
        d = sample()
        d["system_cts"]["peripherals"]["gestures"].update(reports=6, effective_hz=120, rejected=0)
        self.assertTrue(evaluate(d)["contract_passed"])

    def test_wake_needs_cycle_and_recovery(self):
        for changes, status in [(dict(s0ix_driver=False), "UNVERIFIED"),
                                (dict(user_wake_count=None), "UNVERIFIED"),
                                (dict(sleep_disabled=None), "UNVERIFIED"),
                                (dict(s0ix_sleep_count=0), "UNVERIFIED"),
                                (dict(s0ix_sleep_count=None), "UNVERIFIED"),
                                (dict(last_sleep=None), "UNVERIFIED"),
                                (dict(lpit_status="failed"), "FAIL")]:
            d = sample()
            row = d["system_cts"]["power_thermal"]["wake"]
            row.update(changes)
            self.assertEqual(gate.cts_verdict(row)[0], status)
            self.assertEqual(evaluate(d)["status"], status)
        self.assertEqual(gate.cts_verdict(dict(evidence_mode="observed_auto"), wake=True)[0], "UNVERIFIED")

    def test_power_revalidates_smc_domains(self):
        for changes in (dict(age_ms=90000), dict(age_ms=-1), dict(state="stale"),
                        dict(value=None), dict(value=True), dict(value=256)):
            d = sample()
            d["system_cts"]["power_thermal"]["domains"]["pkg_temp"].update(changes)
            self.assertEqual(evaluate(d)["status"], "FAIL")
        d = sample()
        d["system_cts"]["power_thermal"]["domains"]["pkg_temp"]["age_ms"] = 2000
        self.assertTrue(evaluate(d)["contract_passed"])

    def test_direct_failure_cannot_hide_behind_metal(self):
        d = sample()
        row = d["system_cts"]["video"]
        direct_error = dict(bootstrap="direct", status="unverified", osstatus=-12908,
                            reason="hardware H.264 encoder creation failed")
        row["direct"] = direct_error
        self.assertEqual(cts_capability_checks(d["system_cts"])["vt_decode"]["status"], "UNVERIFIED")
        self.assertEqual(gate.cts_verdict(row)[0], "FAIL")
        self.assertFalse(evaluate(d)["contract_passed"])
        self.assertEqual(evaluate(d)["checks"]["probes"]["video"]["status"], "FAIL")
        del row["direct"]
        self.assertEqual(gate.cts_verdict(row)[0], "UNVERIFIED")
        self.assertEqual(evaluate(d)["status"], "UNVERIFIED")
        metal = {k: v for k, v in row.items() if k not in
                 ("source", "collector", "evidence_mode", "cts_v_required")}
        pair = {"direct": dict(bootstrap="direct", osstatus=-12906),
                "metal-first": dict(bootstrap="metal-first", frames=1, hardware_decode=True, status="observed")}
        with patch.object(cts, "build", return_value="probe"), patch.object(cts, "_decoder_control", return_value=pair), \
             patch.object(cts, "_run_vt", side_effect=[(0, direct_error), (0, metal)]) as run:
            result = cts.video()
        self.assertEqual([c.kwargs["metal_first"] for c in run.call_args_list], [False, True])
        self.assertEqual(result["evidence_mode"], "failed")
        self.assertEqual(result["direct"]["osstatus"], -12908)
        self.assertTrue(result["hardware_encode"])
        self.assertIn("-12908", result["reason"])
        self.assertIn("-12906", cts_capability_checks({"video":result})["vt_decode"]["reason"])

    def test_direct_evidence_must_be_independent_and_complete(self):
        for changes in (dict(bootstrap="metal-first"), dict(metal_init_ms=True),
                        dict(metal_device="primed"), dict(frames=23), dict(hardware_decode=False),
                        dict(startup_to_first_frame_ms=1), dict(encode_fps=float("nan")),
                        dict(rc=1), dict(osstatus=-12908)):
            d = sample()
            v = d["system_cts"]["video"]
            v["direct"].update(changes)
            with self.subTest(changes=changes):
                self.assertEqual(gate.cts_verdict(v)[0], "FAIL")
                self.assertEqual(evaluate(d)["status"], "FAIL")
        v["direct"] = dict(status="unverified", reason="probe unavailable")
        self.assertEqual(evaluate(d)["status"], "UNVERIFIED")

    def test_video_bootstrap_source_and_cold_start(self):
        for changes in (dict(bootstrap="unknown"), dict(bootstrap="direct"), dict(source="vt_roundtrip"),
                        dict(metal_device=" "), dict(metal_init_ms=-1), {}):
            d = sample()
            row = d["system_cts"]["video"]
            if not changes:
                del row["bootstrap"]
            row.update(changes)
            self.assertEqual(evaluate(d)["status"], "FAIL")
        d = sample()
        row = d["system_cts"]["video"]
        row.update(metal_init_ms=0)
        self.assertTrue(evaluate(d)["contract_passed"])
        payload = {k: v for k, v in row.items() if k not in ("collector", "evidence_mode", "source", "direct", "cts_v_required")}
        for bootstrap, mode in (("unknown", "failed"), ("direct", "failed"), ("metal-first", "unverified")):
            with patch.object(cts, "build", return_value="vt_roundtrip"), \
                 patch.object(cts, "_run_vt", return_value=(0, dict(payload, bootstrap=bootstrap))):
                self.assertEqual(cts.collect(lambda: cts.video(quick=True))["evidence_mode"], mode)
        row.update(source="vt_roundtrip", bootstrap="direct", metal_device=None)
        self.assertEqual(evaluate(d)["status"], "UNVERIFIED")

    def test_invalid_metadata_json(self):
        for changes in (dict(evidence_mode=["observed_auto"]), dict(evidence_mode={}),
                        dict(evidence_mode="unverified", reason=123), dict(reason=None)):
            d = {"system_cts": {"network": {"wifi": changes}}}
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp)/"invalid.json"
                path.write_text(json.dumps(d))
                p = subprocess.run([sys.executable, "-B", SUITE/"ui_smoothness_6layer.py",
                                    "--json", "--mode", "signoff", "--evidence", path],
                                   text=True, capture_output=True)
                self.assertEqual(p.returncode, 1)
                self.assertFalse(p.stderr)
                result = json.loads(p.stdout)
                self.assertEqual(result["status"], "INCOMPARABLE")
                self.assertFalse(result["signoff"])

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
            self.assertFalse(evaluate(dict(sample(), system_cts=data))["contract_passed"])

    def test_mixed_thresholds(self):
        base = metrics()
        ok = mixed.judge(base, dict(base, jitter_p99_us=40))
        self.assertEqual(ok["delta"]["jitter_p99_us"], 15)
        self.assertTrue(evaluate(dict(sample(), mixed_criticality=ok))["contract_passed"])
        for key, value in dict(late=1, overloads=1, ipc_p99_us=1000.01, ui_p_ratio=.98, bg_p_ratio=.21).items():
            row = mixed.judge(base, dict(base, **{key: value}))
            self.assertEqual(row["evidence_mode"], "failed")
            row["evidence_mode"] = "observed_auto"
            self.assertFalse(evaluate(dict(sample(), mixed_criticality=row))["contract_passed"])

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
