from copy import deepcopy
import hashlib
import json
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
LAB = ROOT / "drivers/integrations/sleep-lab"
OC = ROOT / "board/flmh-2024/opencore"
sys.path[:0] = map(str, [LAB, OC, ROOT / "tools/perf-suite"])
import build_s0ix as build
import collect_evidence as collect
from evidence import check
from gen_efi_config import compose
from night_shift_probe import delta
import stage_s0ix_config as stage


def baseline():
    return {
        "NVRAM": {"Add": {stage.GUID: {"boot-args": "amfi=0x80  ipc_control_port_options=0 -keep"}}},
        "Kernel": {
            "Patch": [dict(Identifier="com.apple.driver.AppleACPIEC", Enabled=False)],
            "Add": [dict(BundlePath=n + ".kext", Enabled=n != "FLMHHybridPM")
                    for n in ("Lilu", "VirtualSMC", "FLMHPlatform", "AMFIPass", "FLMHHybridPM")],
        },
        "ACPI": {"Add": [dict(Path="SSDT-PNLF.aml", Enabled=False)]},
    }


class StageTests(unittest.TestCase):
    def test_profiles_byte_exact(self):
        expected = {
            "daily-native": "5677035620811bfc4177058ca33a448941e3e8a153296b980d8e73e39a58b555",
            "lab-e1-zerocopy": "b648fe1f061b7832b8bb4387d5c72e0baee794fbba8b77d4f356761c48dcf129",
            "lab-nmtrust": "8fd7b2e6e8e200a22cb38d55f7970759c1c73e121a125bb2dc2d7833984e6aca",
            "lab-no-ec-patch": "36f13ac1c95c4ff5a9cc37fd62062c787f58e51e137c7af72c0ca0fa9ac7ce77",
            "lab-s0ix": "ce2668973d821a821fafac22725f74b661f6b0b6d04322ad32b8c92e7c9732a3",
            "lab-ui-pcore": "0a09e3472b9f809e3f41e38e04558c7f7842c382cff7321788f5c19e0c241db3",
        }
        for name, sha in expected.items():
            self.assertEqual(hashlib.sha256(plistlib.dumps(compose(name))).hexdigest(), sha)

    def test_existing_and_absent(self):
        for existing in (False, True):
            base = baseline()
            if existing:
                base["ACPI"]["Add"].extend(dict(Path=n, Enabled=True) for n in reversed(stage.TABLES))
                base["Kernel"]["Add"].insert(1, dict(BundlePath=stage.NAME, Enabled=False))
            saved = deepcopy(base)
            result = stage.overlay(base)
            self.assertEqual(saved, base)
            self.assertEqual(stage.overlay(result), result)
            stage.check_diff(base, result)
            stage.check_diff(result, result)
            self.assertEqual(len(result["ACPI"]["Add"]), 5)
            self.assertEqual(result["Kernel"]["Add"][-1], stage.KEXT)
            self.assertEqual(stage.nv(result)["boot-args"], stage.nv(base)["boot-args"] + " " + stage.ARGS)

    def test_drift(self):
        base = baseline()
        for change in (lambda c: c["Kernel"]["Patch"][0].update(Enabled=True),
                       lambda c: c["Kernel"]["Add"][0].update(Enabled=1),
                       lambda c: c["ACPI"]["Add"][0].update(Enabled=True),
                       lambda c: c["ACPI"]["Add"].pop(),
                       lambda c: c["Kernel"]["Add"].reverse(),
                       lambda c: c["Kernel"]["Add"][-1].update(MinKernel=""),
                       lambda c: stage.nv(c).update({"boot-args": "-other " + stage.ARGS})):
            result = stage.overlay(base)
            change(result)
            with self.assertRaises((ValueError, KeyError)):
                stage.check_diff(base, result)

    def test_reject_bad_baseline(self):
        for change in (lambda c: c["Kernel"]["Patch"][0].update(Enabled=True),
                       lambda c: c["Kernel"]["Add"][3].update(Enabled=False),
                       lambda c: c["Kernel"]["Add"][4].update(Enabled=True),
                       lambda c: c["ACPI"]["Add"][0].update(Enabled=True),
                       lambda c: c["ACPI"]["Add"].append(dict(Path="ssdt-pnlf.aml", Enabled=False)),
                       lambda c: stage.nv(c).update({"boot-args": stage.nv(c)["boot-args"] + " -s0ixl12"})):
            base = baseline()
            change(base)
            with self.assertRaises(ValueError):
                stage.overlay(base)

    def test_resources_and_revision(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "ACPI").mkdir()
            (root / "file").write_text("test")
            (root / "ACPI/link").symlink_to(root / "file")
            for name in ("missing", "../file", "link", str(root / "file")):
                with self.assertRaises(ValueError):
                    stage.resource(root / "ACPI", name)
            with patch.object(build, "output", return_value="0" * 40):
                with self.assertRaises(ValueError):
                    build.export(root, "S0ix", root / "work")
            self.assertFalse((root / "work").exists())
        self.assertEqual(hashlib.sha256(build.PATCH.read_bytes()).hexdigest(), build.PATCH_SHA)


class ProbeTests(unittest.TestCase):
    def test_interval(self):
        start = "2026-12-22 20:00:00 +0800 Sleep Entering Sleep state due to 'Clamshell Sleep'"
        wake = "2026-12-22 20:01:40 +0800 Wake Wake from Deep Idle due to LID0/Lid Open"
        dark = "2026-12-22 20:00:09 +0800 DarkWake DarkWake from Deep Idle due to XHCI"
        self.assertFalse(collect.interval(start, 0))
        self.assertFalse(collect.interval(start + "\n" + wake, 2000000000))
        self.assertEqual(collect.interval("\n".join((start, dark, dark, wake)), 0)["darkwakes"], 1)
        resleep = start.replace("20:00:00", "20:00:20").replace("Clamshell Sleep", "Maintenance")
        self.assertEqual(collect.interval("\n".join((start, dark, resleep, wake)), 0)["darkwakes"], 1)
        window = collect.interval(start + "\n" + wake, 0)
        driver = {"Sleep count": 1, "Last DSM entry/exit": True, "Last residency us": 97500000,
                  "Last C-state percent": {"PC10": 98}, "Last SOC-M S0i2.1 percent": 97,
                  "Last IOE-P S0i2.1 percent": 96,
                  "PCI-PM L1.2 last sleep": json.loads((LAB / "example.json").read_text())["last_sleep"]}
        self.assertEqual(check(collect.normalize(driver, window, False, {"pci": "15b7:5017"})), [])
        for state, disk in ((True, {}), (False, None), (None, {})):
            self.assertTrue(check(collect.normalize(driver, window, state, disk)))
        stale = dict(window, sleep_count=2)
        self.assertTrue(check(collect.normalize(driver, stale, False, {"pci": "15b7:5017"})))
        blank = collect.normalize({}, {}, True, None)
        result = subprocess.run([sys.executable, "-B", LAB / "evidence.py"], input=json.dumps(blank),
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(len(json.loads(result.stdout)["missing_or_failed"]), 8)

    def test_storage_join(self):
        pci = {"vendor-id": bytes.fromhex("b7150000"), "device-id": bytes.fromhex("17500000"),
               "IORegistryEntryChildren": [{"IORegistryEntryID": 42}]}
        child = {"IOObjectClass": "IONVMeController", "Model Number": "WD PC SN740", "IORegistryEntryID": 42}
        self.assertEqual(collect.storage([pci], [child])["pci"], "15b7:5017")
        child["IORegistryEntryID"] += 1
        self.assertIsNone(collect.storage([pci], [child]))

    def test_gamma(self):
        before = dict(supported=True, enabled=False, agdc_gamma=1, accel_gamma=1,
                      pipe_a_gamma_size=1024, accel_loads=5, accel_fail=0, agdc_answers=3)
        after = dict(before, enabled=True, accel_loads=6)
        self.assertTrue(delta(before, after)["toggle_and_load_observed"])
        for change in (dict(accel_fail=1), dict(enabled=False), dict(accel_loads=1),
                       dict(accel_loads=None), dict(supported=None), dict(pipe_a_gamma_size=None)):
            self.assertFalse(delta(before, dict(after, **change))["toggle_and_load_observed"])
