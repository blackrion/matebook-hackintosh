import json
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OC = ROOT / "board/flmh-2024/opencore"
LAB = ROOT / "drivers/integrations/sleep-lab"
sys.path[:0] = map(str, [OC, ROOT / "tools", LAB])
from cpu_status import apic_map
from gen_efi_config import compose, GUID
from evidence import check, check_matrix, load_record


class SleepLab(unittest.TestCase):
    def test_isolation(self):
        daily = plistlib.loads((OC / "config.template.plist").read_bytes())
        self.assertEqual(compose("daily-native"), daily)
        for path in (OC / "profiles").glob("*.json"):
            config = compose(path.stem)
            args = config["NVRAM"]["Add"][GUID]
            if path.stem == "lab-s0ix":
                tables = config["ACPI"]["Add"]
                self.assertEqual([item["Path"] for item in tables[-4:] if item["Enabled"]],
                                 ["SSDT-DEEPIDLE.aml", "SSDT-LID-PRW0.aml",
                                  "SSDT-LIDWAKE.aml", "SSDT-PWRB-PRW0.aml"])
                del tables[-4:]
                kext = config["Kernel"]["Add"].pop()
                self.assertTrue(kext["Enabled"])
                self.assertEqual(kext["BundlePath"], "S0ixStandby.kext")
                self.assertEqual(kext["ExecutablePath"], "Contents/MacOS/S0ixStandby")
                self.assertEqual(kext["PlistPath"], "Contents/Info.plist")
                base = daily["NVRAM"]["Add"][GUID]["boot-args"]
                self.assertEqual(args["boot-args"], base + " -s0ixlpssd3 -s0ixecfilter"
                                 " -s0ixtpmidle s0ixltrignore=0x02000000 -s0ixl12 -s0ixl12noclkpm")
                args["boot-args"] = base
                self.assertEqual(config, daily)
            else:
                self.assertEqual(config["ACPI"]["Add"], daily["ACPI"]["Add"])
                self.assertNotIn(b"s0ix", plistlib.dumps(config).lower())

    def test_cycle(self):
        good = json.loads((LAB / "example.json").read_text())
        self.assertEqual(check(good), [])
        for key in good:
            self.assertTrue(check({k: v for k, v in good.items() if k != key}))
        for key, value in (("pc10_pct", True), ("slp_s0_pct", 0), ("soc_m_s0i2_1_pct", 101),
                           ("ioe_p_s0i2_1_pct", float("nan")), ("cycle", 8),
                           ("last_sleep", good["last_sleep"].replace("same", "changed")),
                           ("last_sleep", good["last_sleep"].replace("restored", "retry exhausted")),
                           ("darkwakes", 1), ("darkwakes", False), ("lid_open_wake", False),
                           ("clamshell_sleep", 1)):
            self.assertTrue(check({**good, key: value}), key)
        raw = (LAB / "example.json").read_text().strip()
        self.assertEqual(load_record(raw), good)
        ok = subprocess.run([sys.executable, "-B", LAB / "evidence.py", LAB / "example.json"],
                            text=True, capture_output=True)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        with tempfile.TemporaryDirectory(prefix="matebook14-native-s0ix-") as tmp:
            for prefix in (
                '"darkwakes": 5',
                '"lid_open_wake": false',
                '"ioe_p_s0i2_1_pct": null',
                '"last_sleep": "#1 D0 retry exhausted"',
            ):
                dup = Path(tmp) / "dup.json"
                dup.write_text("{" + prefix + ", " + raw[1:])
                with self.assertRaises(ValueError):
                    load_record(dup.read_text())
                res = subprocess.run([sys.executable, "-B", LAB / "evidence.py", dup],
                                     text=True, capture_output=True)
                self.assertEqual(res.returncode, 2, prefix)

    def test_matrix_cli_and_0113_fields(self):
        good = json.loads((LAB / "example.json").read_text())
        c1 = dict(
            good,
            cycle=1,
            pme_status_at_wake="none of 17 bus-0 functions had PME_Status set at wake",
            ec_replay_result="#1: 1 methods, 0 failed",
            hibernation_resume=False,
        )
        c2 = dict(
            c1,
            cycle=2,
            last_sleep=good["last_sleep"].replace("#1 ", "#2 "),
            ec_replay_result="#2: 0 methods, 0 failed",
        )
        matrix = dict(
            schema="flmh-s0ix-matrix-v1",
            label="clamshell-2x",
            kext_version="0.11.3",
            boot_args="-s0ixlpssd3 -s0ixecfilter -s0ixtpmidle",
            wake_mode="clamshell",
            expected_cycles=2,
            cycles=[c1, c2],
        )
        self.assertTrue(check_matrix(matrix, expected_version="0.11.3")["passed"])
        with tempfile.TemporaryDirectory(prefix="matebook14-native-s0ix-") as tmp:
            mp = Path(tmp) / "matrix.json"
            mp.write_text(json.dumps(matrix))
            ok = subprocess.run(
                [sys.executable, "-B", LAB / "evidence.py", "--matrix",
                 "--expected-version", "0.11.3", mp],
                text=True, capture_output=True,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            out = json.loads(ok.stdout)
            self.assertTrue(out["passed"])
            self.assertEqual(out["summary"]["passed_cycles"], 2)

            bad_ver = subprocess.run(
                [sys.executable, "-B", LAB / "evidence.py", "--matrix",
                 "--expected-version", "0.10.0", mp],
                text=True, capture_output=True,
            )
            self.assertEqual(bad_ver.returncode, 1)

            cmp = subprocess.run(
                [sys.executable, "-B", LAB / "evidence.py", "--compare", mp, mp],
                text=True, capture_output=True,
            )
            self.assertEqual(cmp.returncode, 0, cmp.stderr)
            self.assertEqual(json.loads(cmp.stdout)["deltas"]["avg_slp_s0_pct"], 0.0)

    def test_cpu_map(self):
        def tree(*ids):
            return [{"IORegistryEntryChildren": [
                {"processor-number": cpu, "processor-lapic": apic} for cpu, apic in ids]}]

        self.assertEqual(apic_map(tree((1, 0), (0, 32))), [(0, 32), (1, 0)])
        for bad in (tree(), tree((0, 0), (1, 0)), tree((0, 0), (0, 32))):
            with self.assertRaises(ValueError):
                apic_map(bad)
