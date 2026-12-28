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

    def test_last_sleep_hardware(self):
        props = {"Sleep count": 1, "Last C-state percent": {"PC2": 98, "PC10": 0},
                 "Last halt C-state percent": {"CC7 (boot core)": 98},
                 "Last IOE-P diagnostics": {"sleep": {"ungated": ["TCSS"], "live": b"raw"}},
                 "Last PCI D-states": {"generation": 1, "GPU 00:02.0": "7d55 D0 -> D0",
                                       "Wi-Fi 00:14.3": "7e40 D0 -> D0", "VPU 00:0b.0": "7d1d D0 -> D0",
                                       "HECI 00:16.0": "7e70 D0 -> D0", "HDA 00:1f.3": "7e28 D3hot -> D3hot",
                                       "other": "aaaa D0 -> D3hot"}}
        result = probe.inventory([node("S0ixStandby", **props)], [])["s0ix"]
        self.assertEqual(result["d0_blockers"], ["GPU 00:02.0", "HECI 00:16.0", "VPU 00:0b.0", "Wi-Fi 00:14.3"])
        self.assertEqual(result["Last PCI D-states"]["HDA 00:1f.3"],
                         dict(device_id="7e28", before="D3hot", after="D3hot"))
        self.assertTrue(result["pci_complete"])
        self.assertEqual(result["pci_generation"], 1)
        for key in ("Last C-state percent", "Last halt C-state percent"):
            self.assertEqual(result[key], props[key])
        self.assertEqual(result["Last IOE-P diagnostics"]["sleep"], ["TCSS"])

    def test_missing_or_partial_standby(self):
        for nodes in ([], [node("S0ixStandby", **{"Last PCI D-states": {"generation": 1, "GPU": "?"}})]):
            result = probe.inventory(nodes, [])["s0ix"]
            for key in ("d0_blockers", "Last PCI D-states", "Last C-state percent", "Last halt C-state percent"):
                self.assertEqual(result[key], "unknown")
        self.assertEqual(probe.last_sleep({"Last PCI D-states": {"GPU": "7d55 D3hot -> D0"}})["d0_blockers"], [])

    def test_power_diff(self):
        policy = dict(SleepDisabled=1, caffeinate=[dict(pid=42, kind="PreventSystemSleep")])
        panel = dict(PSR2=0, FBC=0, DC5=dict(count=2, allowed=0, reason="blocked"))
        a = dict(boot="a", power=probe.power_snapshot(policy, panel, "pc3=5 pc10=2"))
        b = dict(boot="a", power=probe.power_snapshot(
            dict(SleepDisabled=0, caffeinate=[]),
            dict(PSR2=1, FBC=1, DC5=dict(count=7, allowed=1)), "pc3=7 pc10=1"))
        diff = probe.power_diff(a, b)
        for name in ("SleepDisabled", "caffeinate", "PSR2", "FBC", "DC5"):
            self.assertTrue(diff[name]["changed"])
        for name in ("SleepDisabled", "caffeinate"):
            self.assertTrue(diff[name]["before_blocked"])
            self.assertFalse(diff[name]["after_blocked"])
        self.assertEqual(diff["DC5"]["delta"], 5)
        self.assertEqual(diff["package"]["deep"], "observed")
        self.assertIsNone(diff["package"]["delta"]["pc10"])
        self.assertEqual(diff["package"]["delta"]["pc3"], 2)

    def test_reboot_or_missing(self):
        a = dict(boot="a", power=dict(ticks={"pc3": 0}, DC5=dict(count=1)))
        b = dict(boot="b", power=dict(ticks={"pc3": 4}, DC5=dict(count=9)))
        for before in (a, {}):
            diff = probe.power_diff(before, b)
            self.assertIsNone(diff["DC5"]["delta"])
            self.assertIsNone(diff["caffeinate"]["changed"])
            self.assertEqual(diff["package"]["deep"], "unknown")


    def test_display_assertion_is_not_system_sleep(self):
        sample = dict(power=dict(caffeinate=[dict(pid=4, kind="PreventUserIdleDisplaySleep")]))
        report = probe.power_diff({}, sample)
        self.assertIsNone(report["caffeinate"]["before_blocked"])
        self.assertFalse(report["caffeinate"]["after_blocked"])
        self.assertIsNone(report["SleepDisabled"]["after_blocked"])
