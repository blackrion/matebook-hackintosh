# SPDX-License-Identifier: MIT
import json
import unittest
from unittest.mock import patch

from acceptance import verify_six_pillars_live as live


class SixPillars(unittest.TestCase):
    def setUp(self):
        self.screen = dict(spdisplays_connection_type="spdisplays_internal",
                           spdisplays_pixelresolution="2880 x 1920", spdisplays_depth="CGSThirtyBitColor",
                           spdisplays_resolution="1440 x 960 @ 120.00Hz")
        self.disk = dict(device_model="test", smart_status="Verified",
                         spnvme_linkspeed="16.0 GT/s", spnvme_linkwidth="x4")
        self.nodes = [
            dict(IOObjectClass="FLMHPlatformNative", CPUIDPCores=4, CPUIDECores=8, CPUIDThreads=16,
                 Fan0RPM=1200, Fan1RPM=1500, BatteryDeciKelvin=3000, KeyboardBacklightLevel=0,
                 FLMHPlatformDiag=dict(pkg_temp_c=55, failure=0, acpi_error=0)),
            dict(IOObjectClass="FLMHLpss", FLMHDiag=dict(step="streaming", i2c_last_result=0)),
            dict(IOObjectClass="FLMHTouchpad", FLMHStats=dict(input_frames_sent=20,
                 input_frames_failed=0, decode_fail_frames=0)),
            dict(IOObjectClass="FLMHKeyboard", FLMHKeyboardStats=dict(keyboard_frames=2, unknown_scans=0)),
            dict(IOObjectClass="IONVMeController", **{"Model Number": "test"}),
            dict(IOObjectClass="AirportItlwm", IORegistryEntryChildren=[dict(IORegistryEntryName="en0")]),
            dict(IOMatchCategory="IOAccelerator", IODVDBundleName="XeVADriver")]
        self.data = dict(nodes=self.nodes, roots=self.nodes, errors={},
                         report=dict(SPDisplaysDataType=[{"spdisplays_device-id": "0x7d55",
                             "spdisplays_mtlgpufamilysupport": "spdisplays_metal3", "spdisplays_ndrvs": [self.screen]}],
                             SPNVMeDataType=[{"_items": [self.disk]}]),
                         panel="bpc=10 bpc10_active=1 psr2=1 fbc=1 dmc_ver=2.23",
                         boot="same", vbl="0", unhandled="0", gpu="bans 0 (watchdog 0)", review=dict(status="verified"),
                         stats={k: str(v) for k,v in live.tier.EXPECTED.items()}, regressions=0,
                         vectors=dict(ok=True, state="native_apple_stock", retired=True),
                         audio=[dict(direction=k, sample_hz=44100, buffer_frames=256, safety_frames=0) for k in ("input","output")],
                         wlan=dict(interface="en0", power=True, phy_mode=6, tx_mbps=2401),
                         settings="SleepDisabled 0", assertions="No assertions")

    def test_observed_and_pending(self):
        rows = live.evaluate(self.data)["pillars"]
        self.assertEqual(set(rows), set(live.LIMITS))
        for key, row in rows.items():
            self.assertEqual(row["status"], "ok", key)
            self.assertTrue(row["pending"])
            self.assertTrue(live.compact(key, row["observed"]))
        json.dumps(rows)

    def test_degradation(self):
        for key, obj, changes in [
            ("display", self.screen, dict(spdisplays_resolution="60 Hz")),
            ("display", self.data, dict(gpu="bans 1 (watchdog 1)")),
            ("display", self.data, dict(unhandled="1")),
            ("media", self.nodes[-1], dict(IODVDBundleName="other")),
            ("media", self.data, dict(review=dict(status="failed"))),
            ("cpu", self.data, dict(regressions=1)),
            ("cpu", self.data, dict(vectors={})),
            ("cpu", self.nodes[0], dict(CPUIDPCores=3)),
            ("input", self.data, dict(audio=None)),
            ("input", self.nodes[2]["FLMHStats"], dict(decode_fail_frames=1)),
            ("input", self.nodes[3], dict(FLMHKeyboardStats=None)),
            ("io", self.disk, dict(smart_status="Failing")),
            ("io", self.data, dict(wlan={})),
            ("power", self.data, dict(assertions="pid 55(caffeinate)")),
            ("power", self.data, dict(settings="SleepDisabled 1")),
            ("power", self.nodes[0], dict(Fan1RPM=None))]:
            with self.subTest(key=key, changes=changes), patch.dict(obj, changes):
                self.assertEqual(live.evaluate(self.data)["pillars"][key]["status"], "check")

    def test_unavailable(self):
        with patch.object(live.tier.base, "run", side_effect=OSError), \
             patch.object(live, "stage", side_effect=ValueError), \
             patch.object(live.tsc_probe, "absolute_clock", side_effect=OSError), \
             patch.object(live.baseline, "default_hal", return_value=None), \
             patch.object(live.tier, "STOCK") as stock:
            stock.read_bytes.side_effect = OSError
            report = live.evaluate(live.collect())
        self.assertIn("ioreg", report["errors"])
        for row in report["pillars"].values():
            self.assertEqual(row["status"], "check")

    def test_diff(self):
        from acceptance.compare_six_pillars import compare
        before = live.evaluate(self.data)
        self.assertEqual(compare(before, before)["changes"], [])
        for obj, delta, path in [
            (self.data, dict(vbl="10"), "display.vbl_miss"),
            (self.data, dict(gpu="bans 1 (watchdog 1)"), "display.wd_ban"),
            (self.disk, dict(smart_status="Failing"), "io.nvme[0].smart_status"),
            (self.data["wlan"], dict(phy_mode=5), "io.wifi.phy_mode"),
            (self.data["wlan"], dict(tx_mbps=866), "io.wifi.tx_mbps"),
            (self.nodes[2]["FLMHStats"], dict(decode_fail_frames=2), "input.FLMHStats.decode_fail_frames"),
            (self.data["vectors"], dict(state="nonstock_unknown", ok=False), "cpu.vectors"),
            (self.nodes[0], dict(Fan1RPM=1900), "power.fans_rpm[1]"),
            (self.nodes[0]["FLMHPlatformDiag"], dict(pkg_temp_c=67), "power.pkg_temp_c"),
            (self.data["audio"][1], dict(safety_frames=48), "input.CoreAudio.output.safety_frames"),
            (self.data["audio"][0], dict(buffer_frames=512), "input.CoreAudio.input.buffer_frames")]:
            with self.subTest(path=path), patch.dict(obj, delta):
                diff = compare(before, live.evaluate(self.data))
                self.assertGreater(diff["alerts"], 0)
                self.assertIn(path, [c["path"] for c in diff["changes"] if c["kind"] == "regression"])

    def test_unknown_reset_and_activity(self):
        from acceptance.compare_six_pillars import compare
        before = live.evaluate(self.data)
        self.nodes[2]["FLMHStats"]["input_frames_sent"] += 1
        self.assertFalse(compare(before, live.evaluate(self.data))["alerts"])
        self.data["audio"][0].pop("safety_frames")
        self.data.update(boot="new", vbl="3")
        after = live.evaluate(self.data)
        self.assertEqual(after["pillars"]["input"]["status"], "check")
        kinds = {c["path"]: c["kind"] for c in compare(before, after)["changes"]}
        self.assertEqual(kinds["input.CoreAudio.input.safety_frames"], "lost")
        self.assertEqual(kinds["display.vbl_miss"], "reset")
        with self.assertRaises(KeyError):
            compare(before, {})
