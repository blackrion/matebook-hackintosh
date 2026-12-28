# SPDX-License-Identifier: MIT
import contextlib
import io
import json
import plistlib
import unittest
from unittest.mock import patch

from acceptance import verify_tier1_live as live


def node(name, *children, **properties):
    return dict(IOObjectClass=name, IORegistryEntryChildren=list(children), **properties)


class TierLive(unittest.TestCase):
    def setUp(self):
        self.loaded = ("org.hacktion.FLMHTouchpad (1)\norg.hacktion.FLMHKeyboard (1)\n"
                       "io.github.yusufklncc.IntelXe (1)\nio.github.yusufklncc.IntelXeFB (1)\n")
        self.sensor = node("AppleMultitouchDevice", **{"Sensor Surface Width": 11760,
                           "Sensor Surface Height": 6959, "Multitouch ID": 339738624, **live.FEATURES})
        self.driver = node("AppleMultitouchTrackpadHIDEventDriver", self.sensor)
        self.interface = node("IOHIDInterface", self.driver, VendorID=1452, ProductID=641)
        self.pad = node("FLMHTouchpad", self.interface)
        self.keyboard = node("FLMHKeyboard", FLMHUnknownScans=[0]*33)
        self.port = node("IOACPIPlatformDevice", node("FLMHSet1Provider", self.keyboard),
                         IORegistryEntryName="PS2K", compatible=b"PNP0303\0")
        self.root = node("root", node("FLMHLpss", self.pad), self.port, node("IntelXe"),
                         node("IntelXeFramebuffer"), *(node(k) for k in sorted(live.CORE)))
        self.diag = dict(step="streaming", failure="", hid_state=2, reset_done=1,
                         hid_desc_ok=1, power_state=2, i2c_last_result=0)
        self.root["IORegistryEntryChildren"][0]["FLMHDiag"] = self.diag
        self.pad["FLMHStats"] = dict(feature_set_count=1, feature_get_count=2, input_frames_sent=0,
                                     input_frames_failed=0, raw_active_frames=0, nonempty_frames=0,
                                     decode_fail_frames=0, typing_suppressed_frames=0, timeout_releases=0)
        self.gpu = dict.fromkeys(live.COUNTERS, 0)

    def test_input_snapshots(self):
        for key, bad in (("step", "retry"), ("failure", "timeout"), ("reset_done", True)):
            with patch.dict(self.diag, {key: bad}):
                self.assertFalse(self.report()["checks"]["FLMHDiag"]["ok"])
        for key, bad in (("input_frames_failed", 1), ("decode_fail_frames", 1), ("timeout_releases", -1)):
            with patch.dict(self.pad["FLMHStats"], {key: bad}):
                self.assertFalse(self.report()["checks"]["FLMHStats"]["ok"])
        self.pad.pop("FLMHStats")
        self.assertEqual(self.report()["status"], "FAIL")

    def report(self, **changes):
        return live.evaluate(self.loaded, self.root, self.gpu, dict(self.gpu, **changes))

    def test_green_cli(self):
        counters = (b"page faults 0 GT resets 0 GuC context resets 2 watchdog 0 CAT errors 0 "
                    b"mtl_dispatch 1 faults 0x2")
        self.keyboard["FLMHUnknownScans"][:3] = [2, 0xe071, 0xe0f1]
        out, err = io.StringIO(), io.StringIO()
        with patch.object(live, "run", side_effect=[self.loaded.encode(), counters,
                          plistlib.dumps(self.root), counters]), patch.object(live.time, "sleep"), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            self.assertEqual(live.main(), 0)
        self.assertEqual(json.loads(out.getvalue())["status"], "PASS")
        self.assertIn("0xE0F1 松开", err.getvalue())

    def test_legacy_even_with_native(self):
        for suffix in ("VoodooPS2Controller", "voodoo.driver.PS2Keyboard", "VoodooI2CServices", "VoodooInput"):
            with self.subTest(suffix=suffix):
                report = live.evaluate(self.loaded+"org."+suffix+" (1)", self.root, self.gpu, self.gpu)
                self.assertEqual(report["status"], "LEGACY_BOOT_DETECTED")
                self.assertEqual(report["checks"]["legacy"]["legacy_active"], ["org."+suffix])

    def test_missing_takeover(self):
        self.driver["IOObjectClass"] = "IOService"
        self.assertEqual(self.report()["status"], "FAIL")

    def test_unrelated_simulator(self):
        self.pad["IOObjectClass"] = "VoodooInputSimulatorDevice"
        self.assertFalse(self.report()["checks"]["touchpad"]["ok"])

    def test_sensor_and_feature(self):
        self.sensor["Sensor Surface Height"] = 6960
        self.assertEqual(self.report()["status"], "FAIL")
        self.sensor["Sensor Surface Height"] = 6959
        self.sensor["Critical Errors"] = 1
        self.assertEqual(self.report()["status"], "FAIL")

    def test_wrong_keyboard_owner(self):
        self.port["compatible"] = b"PNP03030\0"
        self.assertEqual(self.report()["status"], "FAIL")

    def test_ring_wrap(self):
        ring = live.scans([34, 0x10081, 0x20081] + list(range(3, 33)))
        self.assertEqual(ring["overwritten"], 2)
        self.assertEqual([e["index"] for e in ring["events"]], list(range(3, 35)))
        self.assertEqual(ring["events"][0]["raw"], "0x0003")
        self.assertEqual([e["action"] for e in ring["events"][-2:]], ["按下", "松开"])

    def test_bad_ring(self):
        for value in ([], [0]*32, [-1]+[0]*32, [1, "x"]+[0]*31):
            self.keyboard["FLMHUnknownScans"] = value
            self.assertEqual(self.report()["status"], "FAIL")

    def test_missing_core(self):
        self.root["IORegistryEntryChildren"].pop()
        self.assertFalse(self.report()["checks"]["ssdt_health"]["ok"])

    def test_gpu_without_dispatch_mask(self):
        counters = b"page faults 0 GT resets 0 GuC context resets 0 watchdog 0 CAT errors 0"
        with patch.object(live, "run", return_value=counters):
            self.gpu = live.gpu_sample()
        self.assertEqual(self.gpu, dict.fromkeys(
            ("page_faults", "gt_resets", "context_resets", "watchdog", "cat_errors"), 0))
        report = self.report()
        self.assertEqual(report["status"], "PASS")
        self.assertNotIn("dispatch_mask", report["checks"]["gpu_faults"]["after"])
        self.assertEqual(self.report(dispatch_mask=0)["status"], "FAIL")
        for key in self.gpu:
            missing = self.gpu.copy()
            del missing[key]
            with self.subTest(key=key):
                self.assertEqual(live.evaluate(self.loaded, self.root, missing, missing)["status"], "FAIL")

    def test_gpu_dispatch_mask_must_stay_readable_and_stable(self):
        self.assertEqual(self.report(dispatch_mask=1)["status"], "FAIL")
        after = self.gpu.copy()
        del after["dispatch_mask"]
        self.assertEqual(live.evaluate(self.loaded, self.root, self.gpu, after)["status"], "FAIL")

    def test_gpu_delta_or_unreadable(self):
        self.assertEqual(self.report(page_faults=1)["status"], "FAIL")
        self.gpu.clear()
        self.assertEqual(self.report()["status"], "FAIL")

    def test_fb_alone_is_insufficient(self):
        self.loaded = self.loaded.replace("IntelXe (1)", "IntelXeFB (1)")
        self.assertEqual(self.report()["status"], "FAIL")
