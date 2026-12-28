# SPDX-License-Identifier: MIT
import unittest

from acpi.audit_power_tables import ACPI, LID, disassemble, inspect_table, report


def tree():
    child = dict(IORegistryEntryName="HWEC", IORegistryEntryChildren=[
        {"IORegistryEntryName": "LID", "acpi-wake-gpe": 110, "acpi-wake-s0-gpe": 110},
        {"IORegistryEntryName": "PWRB", "acpi-wake-type": 1}])
    for name in ("LPCB", "PC00", "_SB", "acpi"):
        child = dict(IORegistryEntryName=name, IORegistryEntryChildren=[child])
    return child


class PowerTables(unittest.TestCase):
    def test_no_retirement_from_counters(self):
        dsdt = r"""Scope (\_SB.PC00.LPCB.HWEC) {
            Name (_GPE, 0x6E)
            Method (XLID, 0) {}
            Method (_Q81, 0) {}
            Device (LID) { Method (_LID, 0) {} }
        }"""
        driver = {"Sleep count": 7, "Total residency us": 123,
                  "Lid device": "_PRW GPE 0x6e, PRW0 GPE 0x6e",
                  "Power button device": "_PRW none, PRW0 GPE 0x6e"}
        result = report(dsdt, tree(), driver)
        self.assertFalse(result["errors"])
        self.assertIn("HWEC._GPE absent or changed",
                      report(dsdt.replace("0x6E", "0x6F"), tree(), driver)["errors"])
        self.assertFalse(result["factory_verified"])
        self.assertTrue(result["retirement"].startswith("HOLD"))
        self.assertIsNone(result["boot_dsdt"][LID+"._PRW"])
        self.assertEqual(len(result["source"]), 4)

    def test_conflict_and_missing_evidence(self):
        dsdt = r"Scope (\_SB.PC00.LPCB.HWEC.LID) { Method (_PRW, 0) { Return (Zero) } }"
        result = report(dsdt, {"IORegistryEntryName": "LID"}, {})
        self.assertIn("DSDT collision "+LID+"._PRW", result["errors"])
        self.assertIn("HWEC/LID missing", result["errors"])
        self.assertIn("S0ixStandby unavailable", result["errors"])

    def test_reject_gpe_and_scope_drift(self):
        source = (ACPI/"sleep-lab/SSDT-LIDWAKE.dsl").read_text()
        for old, new in [("0x6E", "0x6F"), ("HWEC.LID", "HWEC.PWRB"), ("Darwin", "Other")]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                inspect_table("LIDWAKE", source.replace(old, new))

    def test_bad_table_before_disassembly(self):
        for raw in (b"", b"DSDT"+bytes(32), b"DSDT"+bytes([36])+bytes(31)):
            with self.assertRaises(ValueError):
                disassemble(raw)
