# SPDX-License-Identifier: MIT
import hashlib
import plistlib
import unittest
from unittest.mock import patch

from acceptance import verify_tier2_live as live
import test_d4_live
from test_tier_live import node


def profile(*parts):
    return {"IOPlatformPowerProfile": {"FrequencyVectors": list(parts)}}


class Retirement(unittest.TestCase):
    def setUp(self):
        f = test_d4_live.Live()
        f.setUp()
        self.f = f
        f.platform.update(BatteryDeciKelvin=3060)
        f.platform["FLMHPlatformDiag"].update(failure=0, acpi_temp_ok=1, acpi_error=0)
        self.plugin = node("X86PlatformPlugin", **profile(b"a", b"a", b"b"))
        self.pm = node("IOPMrootDomain", AppleClamshellState=False, AppleClamshellCausesSleep=False)
        children = f.root["IORegistryEntryChildren"]
        children[0] = node("IOPCIDevice", children[0], IORegistryEntryName="I2C0", IORegistryEntryLocation="15")
        children.extend([self.plugin, self.pm])
        self.loaded = f.old + "".join("test."+k+" (1)\n" for k in ("CpuTscSync", "NVMeFix", "S0ixStandby"))
        self.lid = {"IORegistryEntryName": "LID", "acpi-wake-gpe": 110, "acpi-wake-s0-gpe": 110}
        self.acpi = node("root", self.lid, {"IORegistryEntryName": "GPI0", "name": b"INTC1083\0"},
                         {"IORegistryEntryName": "PWRB", "acpi-wake-type": 1},
                         {"IORegistryEntryName": "EC"}, {"IORegistryEntryName": "USBX",
                         "device-properties": dict(kUSBSleepPowerSupply=5100, kUSBWakePowerSupply=5100,
                                                   kUSBSleepPortCurrentLimit=2100, kUSBWakePortCurrentLimit=2100)})
        self.data = dict(acpi=self.acpi, stock=profile(b"a", b"a", b"b"), stats=live.EXPECTED.copy(), errors={})

    def run_stage(self, stage="2c", **kwargs):
        return live.evaluate(self.loaded, self.f.root, self.f.samples, self.f.samples,
                             stage=stage, evidence=self.data, **kwargs)

    def test_stages(self):
        r = self.run_stage()
        self.assertEqual((r["status"], len(r["checks"])), ("PASS", 20))
        self.assertTrue(r["checks"]["hybrid_sched_status"]["native_dualq_candidate"])
        self.assertEqual(self.run_stage("2b")["status"], "FAIL")
        self.loaded += "test.IntelHybridCores (1)\n"
        self.assertEqual(self.run_stage("2b")["status"], "PASS")
        self.assertEqual(self.run_stage()["status"], "FAIL")

    def test_2a_observes_patched(self):
        self.loaded += "test.CPUFriend (1)\n"
        self.plugin.update(profile(b"new"))
        self.plugin["cf-frequency-data"] = plistlib.dumps(profile(b"new"))
        self.acpi["IORegistryEntryChildren"].append({"IORegistryEntryName": "TPDX"})
        r = self.run_stage("2a")
        self.assertEqual((r["status"], len(r["checks"])), ("PASS", 17))
        self.assertTrue(r["observations"]["c_ssdt_retirement"]["TPDX"])
        v = r["observations"]["xcpm_native_vectors"]
        self.assertEqual(v["state"], "patched_by_cpufriend")
        self.assertEqual(v["live_sha256"], [hashlib.sha256(b"new").hexdigest()])
        self.assertFalse(self.run_stage()["checks"]["xcpm_native_vectors"]["ok"])

    def test_order_count_and_missing(self):
        for p in (profile(b"a", b"b", b"a"), profile(b"a", b"b"), profile(), profile(b""), None):
            self.data["stock"] = p
            v = self.run_stage()["checks"]["xcpm_native_vectors"]
            self.assertFalse(v["ok"])
            self.assertIn(v["state"], ("unavailable", "nonstock_unknown"))

    def test_residual_provider(self):
        for key in ("CPUFriend", "CPUFriendDataProvider"):
            with patch.object(self, "loaded", self.loaded+"test."+key+" (1)\n"):
                self.assertEqual(self.run_stage()["status"], "FAIL")
        self.plugin["cf-frequency-data"] = b"bad"
        self.assertEqual(self.run_stage()["status"], "FAIL")

    def test_missing_sysctls(self):
        for key in live.EXPECTED:
            with patch.dict(self.data["stats"], {key: None}):
                self.assertFalse(self.run_stage()["checks"]["hybrid_sched_status"]["ok"])

    def test_acpi_effects(self):
        for obj, key, value in ((self.data, "acpi", None), (self.pm, "AppleClamshellState", 0),
                                (self.lid, "acpi-wake-gpe", 0), (self.f.platform, "BatteryDeciKelvin", 0xffffffff)):
            with patch.dict(obj, {key: value}):
                self.assertFalse(self.run_stage()["checks"]["c_ssdt_retirement"]["ok"])
        self.acpi["IORegistryEntryChildren"].append({"IORegistryEntryName": "TPDX"})
        self.assertEqual(self.run_stage()["status"], "FAIL")

    def test_wrong_controller(self):
        self.f.root["IORegistryEntryChildren"][0]["IORegistryEntryLocation"] = "16"
        self.assertFalse(self.run_stage()["checks"]["c_ssdt_retirement"]["ok"])

    def test_backlight(self):
        for level in range(3):
            self.f.platform.update(KeyboardBacklightLevel=level)
            self.f.platform["FLMHPlatformDiag"].update(kbd_bl_level=level)
            self.assertEqual(self.run_stage(expect_backlight=level, wake_after=99)["status"], "PASS")
            self.assertEqual(self.run_stage(expect_backlight=(level+1)%3)["status"], "FAIL")
        self.assertEqual(self.run_stage(wake_after=100)["status"], "FAIL")
        self.f.platform.update(BacklightRestoreFailed=True)
        self.assertEqual(self.run_stage(expect_backlight=2)["status"], "FAIL")
