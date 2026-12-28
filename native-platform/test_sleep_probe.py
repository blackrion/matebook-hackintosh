# SPDX-License-Identifier: MIT
import unittest

from power import sleep_probe as probe
from test_tier_live import node


class SleepProbe(unittest.TestCase):
    def test_missing_reset_and_zero(self):
        raw = "pc3=1 pc6=0 pc7=0 pc8=0 pc9=0 pc10=0"
        self.assertEqual(probe.package("", "")["deep"], "unknown")
        self.assertEqual(probe.package(raw, raw)["deep"], "no_progress")
        self.assertEqual(probe.package(raw, raw.replace("pc3=1", "pc3=0"))["deep"], "unknown")
        self.assertEqual(probe.package(raw, raw+" pc10=7")["deep"], "observed")

    def test_policy(self):
        ctx = dict(power="AC Power", profiles={"AC Power": {"sleep": 0}}, SleepDisabled=1)
        report = probe.policy(ctx, " PreventSystemSleep 0\n PreventUserIdleSystemSleep 1\n0x4=USB owner=Disk",
                              "2026-12-23 22:55:53 +0800 Sleep  Entering Sleep\nAssertions Sleep")
        self.assertTrue(report["sleep_disabled"])
        self.assertTrue(report["idle_timer_off"])
        self.assertEqual(report["assertions"], {"PreventSystemSleep": 0, "PreventUserIdleSystemSleep": 1})
        self.assertEqual(report["usb_assertions"], ["Disk"])
        self.assertEqual(report["recent_events"], [("2026-12-23 22:55:53 +0800", "Sleep")])
        ctx.update(power=None, SleepDisabled=None)
        unknown = probe.policy(ctx, "", "")
        self.assertIsNone(unknown["idle_timer_off"])
        self.assertIsNone(unknown["sleep_disabled"])

    def test_wake_and_storage(self):
        acpi = [node("device", IORegistryEntryName="LID", **{"acpi-wake-gpe": 110}),
                node("device", IORegistryEntryName="RP10")]
        nvme = node("IONVMeController", apst=True, **{"Serial Number": "private"})
        pci = node("IOPCIDevice", nvme, **{"pci-aspm-default": 2})
        result = probe.inventory([pci, node("S0ixStandby", **{"Sleep count": 0})], acpi)
        self.assertEqual(result["wake"]["LID@"]["acpi-wake-gpe"], 110)
        self.assertIsNone(result["wake"]["RP10@"]["_S0W"])
        self.assertEqual(result["pci"][0]["exposed"], {"pci-aspm-default": 2})
        self.assertTrue(result["nvme"][0]["apst"])
        self.assertNotIn("private", str(result))
        self.assertEqual(result["s0ix"]["Sleep count"], 0)
        self.assertIsNone(result["s0ix"]["Total residency us"])
