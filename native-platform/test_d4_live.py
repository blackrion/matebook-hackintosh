# SPDX-License-Identifier: MIT
import unittest
from unittest.mock import patch

from acceptance import verify_tier2_live as two, verify_tier3_live as three
import test_tier_live as one


class Live(unittest.TestCase):
    def setUp(self):
        fixture = one.TierLive()
        fixture.setUp()
        self.root = fixture.root
        self.old = fixture.loaded + "org.hacktion.FLMHPlatformNative (1)\n"
        self.samples = fixture.gpu
        self.platform = one.node("FLMHPlatformNative", CPUIDPCores=4, CPUIDECores=8, CPUIDThreads=16,
            HWPVerified=True, AppliedEPP=48, PolicyValid=True, RestorePending=False, ExternalConnected=True,
            Fan0RPM=0, Fan1RPM=3000, KeyboardBacklightLevel=1, BacklightRestoreFailed=False,
            PackageThermalDelta=24, BatteryDeciKelvin=0xffffffff)
        children = self.root["IORegistryEntryChildren"]
        self.battery = next(n for n in children if n["IOObjectClass"] == "AppleSmartBattery")
        self.battery.update(ExternalConnected=True, IORegistryEntryChildren=[self.platform])
        self.native = "".join(line for line in self.old.splitlines(True) if "IntelXe" not in line)
        self.display = dict(width=2880, height=1920, hz=119.999, encoding="--"+"B"*10+"G"*10+"R"*10,
                            name="Xe", registryID=123)
        self.services = []
        for name in ("XeFramebuffer", "XeGraphics"):
            self.native += "org.hacktion."+name+" (1)\n"
            keys = (three.FAULTS[name]+" "+three.OTHER[name]).split()
            self.services.append(one.node(name, XeCounters=dict.fromkeys(keys, 0)))
        self.services[1].update(IOMatchCategory="IOAccelerator", MetalPluginName="XeMTLDriver",
                                IORegistryEntryID=123)

    def tier2(self):
        return two.evaluate(self.old, self.root, self.samples, self.samples)

    def switch(self):
        nodes = self.root["IORegistryEntryChildren"]
        panel = next(n for n in nodes if n["IOObjectClass"] == "AppleBacklightDisplay")
        nodes.remove(panel)
        self.services[0]["IORegistryEntryChildren"].append(one.node("IODisplayConnect", panel))
        nodes[:] = [n for n in nodes if not n["IOObjectClass"].startswith("IntelXe")] + self.services

    def tier3(self):
        return three.evaluate(self.native, self.root, self.display)

    def test_platform(self):
        result = self.tier2()
        self.assertEqual(result["status"], "PASS")
        self.assertEqual(result["checks"]["BatteryDeciKelvin"]["state"], "expected_absent_without_btmp")
        self.battery["ExternalConnected"] = False
        self.assertEqual(self.tier2()["status"], "FAIL")
        self.platform.update(ExternalConnected=False, AppliedEPP=128)
        for level in range(3):
            self.platform.update(KeyboardBacklightLevel=level)
            self.assertEqual(self.tier2()["status"], "PASS")

    def test_platform_diag(self):
        diag = dict(step=4, failure=32, wake_count=100, ac_power=1, interactive=0,
                    cpuid_model=0xaa, core_topology=0x040810, hwp_enabled=1,
                    epp_before=48, epp_after=48, pkg_temp_c=86, acpi_temp_ok=0,
                    acpi_fan_ok=1, acpi_kbd_bl_ok=1, kbd_bl_level=1, acpi_error=1, last_failure=32)
        self.platform.update(FLMHPlatformDiag=diag)
        self.assertEqual(self.tier2()["status"], "PASS")
        for bad in (None, {}, dict(diag, failure=35), dict(diag, epp_after=128),
                    dict(diag, acpi_error=4), dict(diag, ac_power=True), dict(diag, kbd_bl_level=0)):
            self.platform.update(FLMHPlatformDiag=bad)
            self.assertEqual(self.tier2()["status"], "FAIL")

    def test_bad_platform(self):
        for key, bad in dict(CPUIDPCores=6, CPUIDThreads=14, HWPVerified=False, RestorePending=True,
                             PackageThermalDelta=256, Fan1RPM=0xffffffff, Fan0RPM=True,
                             KeyboardBacklightLevel=3, BacklightRestoreFailed=True, AppliedEPP=256).items():
            with self.subTest(key=key), patch.dict(self.platform, {key: bad}):
                self.assertEqual(self.tier2()["status"], "FAIL")

    def test_old_platform(self):
        self.old += "com.flmh.FLMHPlatform (1)\norg.VoodooI2C (2)"
        self.assertEqual(self.tier2()["status"], "LEGACY_BOOT_DETECTED")

    def test_tier2_requires_graphics(self):
        self.switch()
        self.assertEqual(self.tier2()["status"], "FAIL")

    def test_native(self):
        self.switch()
        self.assertEqual(self.tier3()["status"], "PASS")

    def test_legacy(self):
        self.switch()
        for name in ("IntelXe", "IntelXeFB", "NVRM", "NMXAGDC", "NMXAccel", "VoodooPS2", "FLMHPlatform"):
            with self.subTest(name=name):
                result = three.evaluate(self.native+"org."+name+" (1)", self.root, self.display)
                self.assertEqual(result["status"], "LEGACY_BOOT_DETECTED")

    def test_missing_pair(self):
        self.switch()
        self.native = self.native.split("org.hacktion.Xe")[0]
        checks = self.tier3()["checks"]
        for name in ("XeGraphics", "XeFramebuffer"):
            self.assertFalse(checks[name]["ok"])

    def test_display(self):
        self.switch()
        for key, value in dict(hz=60, width=1920, encoding="8-bit", registryID=124, name="").items():
            with self.subTest(key=key), patch.dict(self.display, {key: value}):
                self.assertEqual(self.tier3()["status"], "FAIL")
        self.services[1].pop("IOMatchCategory")
        self.assertEqual(self.tier3()["status"], "FAIL")

    def test_unrelated_display(self):
        self.switch()
        self.root["IORegistryEntryChildren"].append(self.services[0]["IORegistryEntryChildren"].pop())
        self.assertFalse(self.tier3()["checks"]["mode"]["ok"])

    def test_faults(self):
        self.switch()
        for node, key in zip(self.services, ("late_flip", "missed_irq")):
            with patch.dict(node["XeCounters"], {key: 1}):
                self.assertEqual(self.tier3()["status"], "FAIL")
            with patch.dict(node["XeCounters"], clear=True):
                self.assertEqual(self.tier3()["status"], "FAIL")
