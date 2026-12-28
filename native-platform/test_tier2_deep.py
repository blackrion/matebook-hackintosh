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

    def prepare_2d(self):
        self.loaded = self.loaded.replace("test.NVMeFix", "test.IntelHybridCores")
        self.touch = dict(IOObjectClass="IOACPIPlatformDevice", IORegistryEntryName="TPL1", name=b"FTSC1000\0")
        self.acpi["IORegistryEntryChildren"].append(self.touch)
        self.disk = dict(device_model="WD PC SN740 SDDPNQD-1T00-1127", smart_status="Verified",
                         spnvme_linkspeed="16.0 GT/s", spnvme_linkwidth="x4")
        self.f.root["IORegistryEntryChildren"].append(
            node("IONVMeController", **{"Model Number": self.disk["device_model"]}))
        self.data.update(bootargs="-v hcpower=2,2 hcboost=0", nvme={"SPNVMeDataType": [{"_items": [self.disk]}]})

    def test_2d_pass(self):
        self.prepare_2d()
        report = self.run_stage("2d")
        self.assertEqual(report["status"], "PASS")
        self.assertEqual(report["checks"]["hcpower"]["value"], "2,2")
        self.assertFalse(self.run_stage("2b")["checks"]["c_ssdt_retirement"]["ok"])

    def test_2d_drivers(self):
        self.prepare_2d()
        for loaded in (self.loaded+"test.NVMeFix (1)\n", self.loaded.replace("IntelHybridCores", "other")):
            with patch.object(self, "loaded", loaded):
                self.assertEqual(self.run_stage("2d")["status"], "FAIL")
        self.data["stats"]["hw.nperflevels"] = 1
        self.assertFalse(self.run_stage("2d")["checks"]["hybrid_sched_status"]["ok"])

    def test_2d_storage(self):
        self.prepare_2d()
        for key, value in (("smart_status", "Failing"), ("smart_status", None), ("spnvme_linkwidth", "x2"),
                           ("spnvme_linkspeed", "8.0 GT/s"), ("device_model", "WD PC SN740 other")):
            with self.subTest(key=key), patch.dict(self.disk, {key: value}):
                self.assertFalse(self.run_stage("2d")["checks"]["nvme_retirement"]["ok"])
        self.data["nvme"] = None
        self.assertEqual(self.run_stage("2d")["status"], "FAIL")

    def test_2d_bootargs(self):
        self.prepare_2d()
        for args in (None, "", "xhcpower=2,2", "hcpower=4,4", "hcpower=2,2 hcpower=2,2", "hcpower=2,20"):
            self.data["bootargs"] = args
            self.assertFalse(self.run_stage("2d")["checks"]["hcpower"]["ok"])

    def test_2d_acpi_and_vectors(self):
        self.prepare_2d()
        for obj, key, value in ((self.touch, "name", b"wrong"), (self.touch, "IORegistryEntryName", "TPDX"),
                                (self.data, "stock", profile(b"other"))):
            with patch.dict(obj, {key: value}):
                self.assertEqual(self.run_stage("2d")["status"], "FAIL")
        self.acpi["IORegistryEntryChildren"].append(node("device", IORegistryEntryName="TPDX"))
        self.assertFalse(self.run_stage("2d")["checks"]["c_ssdt_retirement"]["ok"])

    def test_2e_retirement(self):
        self.prepare_2d()
        self.data.update(tsc_monotonic=dict(threads=16, samples=320000, regressions=0,
                                            kernel_tsc_lines=1, kernel_errors=[]))
        self.assertEqual(self.run_stage("2e")["status"], "FAIL")
        self.loaded = self.loaded.replace("test.CpuTscSync (1)\n", "")
        report = self.run_stage("2e")
        self.assertEqual((report["status"], len(report["checks"])), ("PASS", 24))
        self.assertEqual(self.run_stage("2d")["status"], "FAIL")
        for driver in ("CPUFriend", "CPUFriendDataProvider", "NVMeFix"):
            with patch.object(self, "loaded", self.loaded+"test."+driver+" (1)\n"):
                self.assertEqual(self.run_stage("2e")["status"], "FAIL")
        for obj, key, value in ((self.disk, "smart_status", "Failing"), (self.data, "bootargs", ""),
                                (self.touch, "name", b"wrong"), (self.data, "stock", profile(b"changed")),
                                (self.data, "tsc_monotonic", None)):
            with patch.dict(obj, {key: value}):
                self.assertEqual(self.run_stage("2e")["status"], "FAIL")
        for key, value in (("threads", 1), ("samples", 0), ("regressions", 1),
                           ("kernel_errors", ["TSC drift"]), ("kernel_tsc_lines", 0)):
            with patch.dict(self.data["tsc_monotonic"], {key: value}):
                self.assertFalse(self.run_stage("2e")["checks"]["tsc_monotonic"]["ok"])
