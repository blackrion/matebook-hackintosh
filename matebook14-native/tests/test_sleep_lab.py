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
from evidence import (
    check,
    check_matrix,
    compare_matrices,
    parse_ec_replay,
    parse_ish_status,
    parse_pme_status,
    parse_sata_devslp_exit,
    parse_sata_link_pm,
    parse_tpm_crb,
)
from gen_efi_config import compose
from night_shift_probe import delta
import stage_s0ix_config as stage


def baseline():
    return {
        "NVRAM": {"Add": {stage.GUID: {"boot-args": "amfi=0x80  ipc_control_port_options=0 -keep"}}},
        "Kernel": {
            "Patch": [dict(Identifier="com.apple.driver.AppleACPIEC", Enabled=False)],
            "Add": [dict(BundlePath=n + ".kext", Enabled=n != "FLMHHybridPM",
                          Arch="Any", MinKernel="", MaxKernel="")
                    for n in ("Lilu", "VirtualSMC", "FLMHPlatform", "AMFIPass", "FLMHHybridPM")],
        },
        "ACPI": {"Add": [dict(Path="SSDT-PNLF.aml", Enabled=False),
                         dict(Path="DSDT-FLMH-SCOPE.aml", Enabled=True)]},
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
            self.assertEqual(len(result["ACPI"]["Add"]), 6)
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


def tile_sample(pct):
    delta = pct * 1000
    return dict(valid=True, generation=1, span_us=3050000,
                sleep=dict(enable=2, s0i2_1_ticks=0xffffffff),
                wake=dict(enable=2, s0i2_1_ticks=delta - 1),
                s0i2_1_delta=delta, s0i2_1_half_us=delta * 61)


def automatic_sample():
    record = json.loads((LAB / "example.json").read_text())
    return dict(record, automatic=True, sleep_disabled=False, interval_valid=True,
                interval=dict(sleep_epoch=100, wake_epoch=200, seconds=100, sleep_count=1,
                              darkwakes=0, clamshell_sleep=True, lid_open_wake=True),
                sn740=dict(pci="15b7:5017"), residency_us=97500000, c_state_percent=dict(PC10=98),
                soc_m=tile_sample(97), ioe_p=tile_sample(96))


class ProbeTests(unittest.TestCase):
    def test_raw_consistency(self):
        good = automatic_sample()
        self.assertEqual(check(good), [])
        for bad in (dict(residency_us=0), dict(residency_us=None), dict(residency_us=1),
                    dict(sn740=None), dict(sn740={}), dict(c_state_percent={"PC10": 0}),
                    dict(interval=dict(good["interval"], darkwakes=1)),
                    dict(interval=dict(good["interval"], sleep_count=2)),
                    dict(interval=dict(good["interval"], seconds=99))):
            self.assertIn("interval_valid", check(dict(good, **bad)))
        for tile in ("soc_m", "ioe_p"):
            for field in ("s0i2_1_delta", "s0i2_1_half_us", "span_us", "sleep", "wake"):
                bad = deepcopy(good)
                del bad[tile][field]
                self.assertEqual(check(bad), [tile])
            for key in ("enable", "s0i2_1_ticks"):
                bad = deepcopy(good)
                bad[tile]["wake"][key] = 0
                self.assertEqual(check(bad), [tile])
            self.assertEqual(check(dict(good, **{tile + "_s0i2_1_pct": 99})), [tile])

    def test_sn740_cycle_formats(self):
        old = json.loads((LAB / "example.json").read_text())
        self.assertEqual(check(old), [])
        line = ("#1 D0 verified, CTL1/2 vs post-write: SleepAction unchanged, "
                "WakeAction unchanged, preRestore unchanged EP 00000001/00000002->00000001/00000002, "
                "restore: D0 restored")
        good = dict(old, last_sleep=line)
        self.assertEqual(check(good), [])
        for bad in (old["last_sleep"].replace("same", "unknown"),
                    line.replace("#1", "#2"), line.replace("D0 restored", "pending D0"),
                    line.replace("->00000001", "->00000003"),
                    line.replace("00000002", "ffffffff"), line.replace(" unchanged", " same"),
                    line.replace(" EP 00000001/00000002->00000001/00000002", "")):
            self.assertEqual(check(dict(old, last_sleep=bad)), ["SN740 D0 / cycle"])
        for phase in ("SleepAction", "WakeAction", "preRestore"):
            for state in ("skipped_ep_off", "invalid_config", "changed"):
                bad = line.replace(phase + " unchanged", phase + " " + state)
                self.assertEqual(check(dict(old, last_sleep=bad)), ["SN740 D0 / cycle"])
        for key in ("pc10_pct", "slp_s0_pct", "soc_m_s0i2_1_pct", "ioe_p_s0i2_1_pct"):
            for value in (None, False, 0, -1, 101):
                self.assertEqual(check(dict(good, **{key: value})), [key])
        self.assertIn("darkwakes", check(dict(good, darkwakes=1)))
        self.assertIn("sleep_disabled", check(dict(good, sleep_disabled=True)))

    def test_sn740_collect_and_latch(self):
        line = ("#1 D0 verified, CTL1/2 vs post-write: SleepAction skipped_ep_off, "
                "WakeAction skipped_ep_off, preRestore changed EP 00000001/00000002->00000000/00000002, "
                "restore: D0 restored")
        tile = dict(generation=1, valid=True, sleep=dict(latch_enable=0), wake=dict(latch_enable=0xffffffff))
        driver = {"PCI-PM L1.2 last sleep": line, "Sleep count": 1, "Last SOC-M diagnostics": tile}
        record = collect.normalize(driver, {}, False, {})
        ctl = record["sn740_ctl"]
        self.assertEqual((ctl["sleep"], ctl["wake"]), ("skipped_ep_off", "skipped_ep_off"))
        self.assertEqual((ctl["pre_restore"], ctl["ep_pre"]), ("changed", "00000000/00000002"))
        self.assertTrue(record["soc_m"]["sleep"]["latch_enable_readable"])
        self.assertFalse(record["soc_m"]["wake"]["latch_enable_readable"])
        self.assertEqual(record["soc_m"]["sleep"]["latch_freshness"], "unverified")
        self.assertIn("SN740 D0 / cycle", check(record))
        old = json.loads((LAB / "example.json").read_text())
        self.assertIn("SN740 D0 / cycle", check(dict(old, sn740_ctl=ctl)))

    def test_generic_pci_dump_power_guard(self):
        code = "\n".join(line[1:] for line in build.PATCH.read_text().splitlines()
                         if line.startswith(("+", " ")))
        capture = code[code.index("struct FlmhDumpGuard"):code.index("// FLMH policy begin")]
        sleep = code.split("void S0ixStandby::pciSleep()", 1)[1].split("\n}", 1)[0]
        source = """
            #include <stdint.h>
            #include <assert.h>
            using IOLock = bool;
            bool locked = false, l12EpOn = false, l12Stopping = false;
            IOLock *l12Lock = &locked;
            void IOLockLock(IOLock *p) { assert(!*p); *p = true; }
            void IOLockUnlock(IOLock *p) { assert(*p); *p = false; }
            constexpr unsigned kIOPCIConfigVendorID = 0, pciCount = 1;
            uint32_t pciDumpMask = 7;
            struct IOPCIDevice {
                unsigned reads = 0;
                uint32_t configRead32(unsigned) { assert(locked && l12EpOn); ++reads; return 0; }
                uint16_t configRead16(unsigned off) { return configRead32(off); }
            } dev;
            struct PciRec {
                IOPCIDevice *dev;
                unsigned bus = 1, slot = 0, fn = 0, pmCap = 4, pcieCap = 8, l1ssCap = 12, ltrCap = 16;
                unsigned pmcsr, lnkCap, lnkCtl, devCap2, devCtl2, l1ssCapReg, l1ssCtl1, l1ssCtl2, ltrMax;
                unsigned pmSleep, lnkCtlSleep, l1ssCtl1Sleep, l1ssCtl2Sleep;
                bool valid, sleepValid, sleepSkipped;
            } pci[] = {{&dev}};
        """ + capture.replace("S0ixStandby::", "") + "void pciSleep()" + sleep + """
            }
            int main() {
                auto &r = pci[0];
                l12EpOn = true;
                pciCapture(r);
                assert(!locked && r.valid && dev.reads);
                // Default pciDumpMask=7 (0.10.21+): bus != 0 is skipped without waking the PCIe link.
                unsigned before = dev.reads;
                pciSleep();
                assert(!locked && !r.sleepValid && r.sleepSkipped && dev.reads == before);
                // With bit 8 set (s0ixpcidumpmask=15), FLMH FlmhDumpGuard still protects 01:00.0.
                pciDumpMask = 15;
                pciSleep();
                assert(!locked && r.sleepValid && !r.sleepSkipped && dev.reads > before);
                l12EpOn = false;
                dev.reads = 0;
                pciSleep();
                assert(!locked && !r.sleepValid && !r.sleepSkipped && !dev.reads);
                pciCapture(r);
                assert(!locked && !r.valid && !dev.reads);
            }
        """
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "dump"
            subprocess.run(["clang++", "-std=c++17", "-x", "c++", "-", "-o", exe],
                           input=source, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_hda_and_restore_guards(self):
        code = "\n".join(line[1:] for line in build.PATCH.read_text().splitlines()
                         if line.startswith(("+", " ")))
        self.assertIn('{"HDA 00:1f.3", 31, 3, 0x7e28}', code)
        self.assertIn("r.bus || r.slot != s.slot || r.fn != s.fn || r.vid != 0x8086", code)
        self.assertIn("r.did != s.did ||", code)
        self.assertIn("r.dev->configRead32(0) != (uint32_t(s.did) << 16 | 0x8086)", code)
        # Execute the patch's capture and formatter with a counting PCI stub.
        types = code[code.index("struct L12Regs {"):code.index("L12Trace l12Trace {}")]
        capture = code[code.index("void S0ixStandby::l12Capture("):code.index("bool S0ixStandby::l12D0()")]
        publish = code.split("void S0ixStandby::l12Publish()", 1)[1].split("\n}", 1)[0]
        source = """
            #include <stdint.h>
            #include <stdio.h>
            #include <assert.h>
            struct Device {
                unsigned reads = 0, ctl1 = 1;
                unsigned configRead32(unsigned off) {
                    ++reads;
                    return off == 0 ? 0x501715b7 : off == 8 ? ctl1 : 2;
                }
                unsigned configRead16(unsigned) { ++reads; return 0; }
            } dev;
            struct PciRec {
                Device *dev;
                unsigned did = 0x5017, vid = 0x15b7, pmCap = 0, pcieCap = 0, l1ssCap = 0;
            } pci{&dev}, *port12 = &pci, *ep12 = &pci;
            bool l12EpOn = false;
            #define IOLockLock(x)
            #define IOLockUnlock(x)
            void setProperty(const char *, const char *line) { puts(line); }
        """ + types + capture.replace("S0ixStandby::", "") + """
            L12Trace l12Last {};
            void publish() """ + publish + """
            }
            int main() {
                auto &t = l12Last;
                t.sleepGen = 1;
                t.result = "D0 verified";
                t.verified = true;
                t.recovery = "D0 restored";
                l12Capture(t.halt);
                l12Capture(t.wake);
                assert(dev.reads == 0);
                l12EpOn = true;
                l12Capture(t.after);
                dev.ctl1 = 0;
                l12Capture(t.preRestore);
                publish();
                dev.ctl1 = ~0u;
                l12Capture(t.wake);
                publish();
                t.halt = t.wake = t.preRestore = t.after;
                publish();
            }
        """
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "capture"
            subprocess.run(["clang++", "-std=c++17", "-x", "c++", "-", "-o", exe],
                           input=source, text=True, check=True)
            skipped, invalid, held = subprocess.check_output([exe], text=True).splitlines()
        sample = collect.parse_sn740(skipped)
        self.assertEqual((sample["sleep"], sample["wake"]), ("skipped_ep_off", "skipped_ep_off"))
        self.assertEqual((sample["pre_restore"], sample["ep_pre"]), ("changed", "00000000/00000002"))
        self.assertEqual(collect.parse_sn740(invalid)["wake"], "invalid_config")
        old = json.loads((LAB / "example.json").read_text())
        self.assertEqual(check(dict(old, last_sleep=held)), [])
        restore = code.split("const char *S0ixStandby::l12Restore()", 1)[1].split("auto ours", 1)[0]
        self.assertNotIn("l12Write(", restore)
        self.assertLess(restore.index("!l12D0()"), restore.index("l12Capture(now)"))
        self.assertIn("l12WakeReady && l12OwnerGen == l12Last.sleepGen && !l12Last.preRestore.ep.valid", restore)
        self.assertLess(restore.index("!now.ep.valid"), restore.index("l12Last.preRestore = now;"))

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
                  "Last SOC-M diagnostics": tile_sample(97),
                  "Last IOE-P diagnostics": tile_sample(96),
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
        self.assertEqual(json.loads(result.stdout)["missing_or_failed"], ["sleep_disabled", "interval_valid", "soc_m", "ioe_p", "pc10_pct",
                         "slp_s0_pct", "soc_m_s0i2_1_pct", "ioe_p_s0i2_1_pct", "darkwakes",
                         "SN740 D0 / cycle", "clamshell_sleep", "lid_open_wake"])

    def test_lid_wake_requests(self):
        start = "2026-12-23 19:04:40 +0800\tSleep           \tEntering Sleep state due to 'Clamshell Sleep'"
        request = "2026-12-23 19:04:41 +0800\tWake Requests   \t[process=powerd request=Maintenance]"
        wake = "2026-12-23 19:05:15 +0800\tWake            \tWake from Deep Idle [CDNVA] : due to LID/Lid Open"
        for sep in ("\t", " "):
            log = "\n".join((start, request, wake, request)).replace("\t", sep)
            window = collect.interval(log, 0)
            self.assertEqual(window["seconds"], 35)
            self.assertEqual(window["darkwakes"], 0)
            self.assertTrue(window["lid_open_wake"])
            self.assertTrue(window["clamshell_sleep"])
        self.assertFalse(collect.interval(start + "\n" + request, 0))
        self.assertFalse(collect.interval(start + "\n" + request.replace("Wake Requests", "Wake"), 0))
        driver = {"Sleep count": 1, "Last DSM entry/exit": True, "Last residency us": 0,
                  "Last C-state percent": {"PC10": 0}, "Last halt C-state percent": {"PC10": 0, "PC2": 99},
                  "Last SOC-M diagnostics": {"generation": 1, "valid": True,
                                             "sleep": {"ppfear": b"\x08" * 8, "ungated": ["LPSS"]}},
                  "Last IOE-P diagnostics": {"generation": 1, "valid": True,
                                             "wake": {"ppfear": b"\x10" * 10}},
                  "Last SOC-M S0i2.1 percent": 0, "Last IOE-P S0i2.1 percent": 96,
                  "Last PCI D-states": {"generation": 1, "GPU 00:02.0": "7d55 D0 -> D0"}}
        data = collect.normalize(driver, window, True, {"pci": "15b7:5017"})
        self.assertTrue(data["interval_valid"])
        self.assertTrue(data["lid_open_wake"])
        self.assertEqual(data["darkwakes"], 0)
        self.assertEqual(data["halt_pc2_pct"], 99)
        self.assertEqual((data["pc10_pct"], data["halt_pc10_pct"], data["slp_s0_pct"]), (0, 0, 0))
        self.assertEqual(data["soc_m"]["sleep"]["ppfear"], "08" * 8)
        self.assertEqual(data["ioe_p"]["wake"]["ppfear"], "10" * 10)
        self.assertEqual(data["pci_d_states"], driver["Last PCI D-states"])
        self.assertEqual(data["ioe_p_s0i2_1_pct"], 96)
        self.assertIn("sleep_disabled", check(data))
        for invalid in (dict(generation=2, valid=True), dict(generation=1, valid=False), None):
            driver["Last IOE-P diagnostics"] = invalid
            data = collect.normalize(driver, window, False, {})
            self.assertIsNone(data["ioe_p_s0i2_1_pct"])
            self.assertEqual(data["soc_m_s0i2_1_pct"], 0)
        self.assertIn("interval_valid", check(dict(data, interval_valid=False)))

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


class ReviewRegression(unittest.TestCase):
    def test_disabled_conflicts(self):
        good = json.loads((LAB / "example.json").read_text())
        for root, pm in ((1, 0), (True, 0), (0, 1), (False, 1), (2, 0)):
            self.assertIs(collect.sleep_disabled(root, f" SleepDisabled {pm}"), True)
        for value in (True, 1, 2, -1):
            self.assertIn("sleep_disabled", check(dict(good, sleep_disabled=value)))
            self.assertIn("SleepDisabled", check(dict(good, sleep_disabled=False,
                                                      root_domain={"SleepDisabled": value})))
        self.assertFalse(check(good))
        self.assertFalse(check(dict(automatic_sample(), sleep_disabled=0, root_domain={"SleepDisabled": False})))
        self.assertIs(collect.sleep_disabled(0, " SleepDisabled 0"), False)
        self.assertIsNone(collect.sleep_disabled(None, ""))

    def test_incomplete_wake(self):
        start = "2026-12-22 20:00:00 +0800 Sleep Entering Sleep due to Clamshell Sleep"
        wake = "2026-12-22 20:01:00 +0800 Wake DarkWake to FullWake due to LidOpen"
        self.assertIsNone(collect.interval(start + "\n" + wake, 0)["darkwakes"])
        resleep = start.replace("20:00:00", "20:00:20")
        self.assertIsNone(collect.interval("\n".join((start, resleep, wake.replace(
            "DarkWake to FullWake", "Wake"))), 0)["darkwakes"])

    def test_truncated_darkwake(self):
        start = "2026-12-23 19:04:40 +0800 Sleep Entering Sleep due to Clamshell Sleep"
        wake = "2026-12-23 19:05:15 +0800 Wake Wake from Deep Idle due to LID/Lid Open"
        for suffix in (" DarkWake", "\tDarkWake  \t", " DarkWake   "):
            dark = "2026-12-23 19:04:55 +0800" + suffix
            window = collect.interval("\n".join((start, dark, wake)), 0)
            self.assertIsNone(window["darkwakes"])
            self.assertEqual(window["seconds"], 35)

    def test_automatic_requires_both_tiles(self):
        good = json.loads((LAB / "example.json").read_text())
        for marker in ("automatic", "interval", "residency_us", "pci_d_states"):
            self.assertIn("soc_m", check(dict(good, **{marker: True})))
        for tile, name in (("soc_m", "SOC-M"), ("ioe_p", "IOE-P")):
            record = automatic_sample()
            del record[tile]
            self.assertEqual(check(record), [tile])
            driver = {"Sleep count": 1, f"Last {name} S0i2.1 percent": 98}
            self.assertIsNone(collect.normalize(driver, {}, False, {})[tile + "_s0i2_1_pct"])
            for bad in (None, {}, dict(valid=False, generation=1), dict(valid=True, generation=2),
                        dict(valid=1, generation=1), dict(valid=True, generation=True)):
                record[tile] = bad
                self.assertEqual(check(record), [tile])

    def test_mtl_snapshot_lock_scope(self):
        # Check the actual patched critical sections, including the unlock
        # boundary before any registry allocation or property publication.
        code = "\n".join(line[1:] for line in build.PATCH.read_text().splitlines()
                         if line.startswith("+"))
        wake = code.split("mtlLast = {};", 1)
        self.assertTrue(wake[0].rstrip().endswith("IOLockLock(l12Lock);"))
        locked = wake[1].split("IOLockUnlock(l12Lock);", 1)[0]
        for field in ("generation", "before", "after", "spanUs"):
            self.assertIn("mtlLast." + field, locked)
        pub = code.split("void S0ixStandby::publishTile(", 1)[1].split(
            "void S0ixStandby::publishMtl()", 1)
        body = pub[1].split("\n}", 1)[0]
        self.assertNotIn("snap.", pub[0] + body)
        before, after = body.split("IOLockUnlock(l12Lock);")
        self.assertIn("IOLockLock(l12Lock);\n\tconst MtlCycle cycle = mtlLast;", before)
        self.assertNotIn("mtlLast", after)
        self.assertEqual(after.count("cycle.spanUs, cycle.generation)"), 2)

    def test_dependency_coverage(self):
        for name, identifier in stage.DEPENDENCIES.items():
            item = dict(BundlePath=name, Arch="x86_64", MinKernel="25.0.0", MaxKernel="25.99.99",
                        ExecutablePath="Contents/MacOS/driver", PlistPath="Contents/Info.plist")
            ver = build.VERSION if name == stage.NAME.casefold() else "1.0.0"
            meta = dict(CFBundleExecutable="driver", CFBundleIdentifier=identifier, CFBundleVersion=ver)
            stage.dependency(item, meta)
            if name == stage.NAME.casefold():
                with self.assertRaises(ValueError):
                    stage.dependency(item, dict(meta, CFBundleVersion="0.10.0"))
            for bad in (dict(Arch="i386"), dict(MinKernel="25.1.0"), dict(MaxKernel="25.8.0"),
                        dict(MinKernel="26.0.0"), dict(MaxKernel="24.99.99"), dict(ExecutablePath=""),
                        dict(ExecutablePath="Contents/MacOS/other"), dict(MaxKernel="invalid")):
                with self.assertRaises(ValueError):
                    stage.dependency(dict(item, **bad), meta)

    def test_aml_order(self):
        base = baseline()
        for position in (0, 2):
            candidate = stage.overlay(base)
            rows = candidate["ACPI"]["Add"]
            rows.insert(position, rows.pop())
            with self.assertRaises(ValueError):
                stage.check_diff(base, candidate)

    def policy(self, assertions):
        lines = build.PATCH.read_text().splitlines()
        begin = next(i for i, line in enumerate(lines) if line.startswith("+// FLMH policy begin"))
        end = lines.index("+// FLMH policy end")
        code = "\n".join(line[1:] for line in lines[begin+1:end])
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "policy"
            subprocess.run(["clang++", "-std=c++17", "-x", "c++", "-", "-o", exe],
                           input="#include <string.h>\n#include <initializer_list>\n#include <stdint.h>\n#include <assert.h>\n" + code +
                           "\nint main(){\n" + assertions + "\n}", text=True, check=True)
            subprocess.run([exe], check=True)

    def test_ctl2_ownership(self):
        self.policy("""
            for (unsigned v : {0x10u, 0x21u, 0x31u})
                assert(flmhOwnedReg(false, v, 0x10, 0x21, 0x31));
            assert(!flmhOwnedReg(false, 0x20, 0x10, 0x21, 0x31));
            assert(!flmhOwnedReg(false, 0x30, 0x10, 0x21, 0x31));
            assert(flmhOwnedReg(true, 0x20, 0x10, 0x21, 0x31));
            assert(flmhOwnedReg(true, 0x30, 0x10, 0x21, 0x31));
            assert(!flmhOwnedReg(true, 0x32, 0x10, 0x21, 0x31));
        """)

    def test_pepd_identity(self):
        self.policy("""
            assert(flmhPepdMatch("INT33A1", 8, "PNP0D80", 8));
            assert(!flmhPepdMatch(nullptr, 8, "PNP0D80", 8));
            assert(!flmhPepdMatch("INT33A1", 8, nullptr, 8));
            assert(!flmhPepdMatch("INT33A2", 8, "PNP0D80", 8));
            assert(!flmhPepdMatch("INT33A1", 8, "PNP0D81", 8));
            assert(!flmhPepdMatch("INT33A1X", 8, "PNP0D80", 8));
            assert(!flmhPepdMatch("INT33A1", 7, "PNP0D80", 8));
            assert(!flmhPepdMatch("INT33A1", 8, "PNP0D80X", 9));
        """)

    def test_ltr_restore_ownership(self):
        self.policy("""
            struct Reg {
                unsigned value = 1, reads = 0, writes = 0, drop = 0;
                bool invalid = false, badReadback = false;
                operator unsigned() {
                    ++reads;
                    return invalid || (badReadback && !(reads & 1)) ? ~0u : value;
                }
                void operator=(unsigned v) { if (++writes > drop) value = v; }
            } r;
            constexpr unsigned m = 1u << 25;
            bool pending = false;
            unsigned saved = 0, halt = 0;
            ltrArm(r, m, pending, saved, halt);
            assert(pending && saved == 1 && halt == (1 | m));
            r.invalid = true;
            r.reads = 0;
            assert(!ltrRestore(r, m, pending, saved));
            assert(pending && r.reads == 3 && r.writes == 1);
            r.invalid = false;
            r.value = 4 | m;
            r.drop = 20;
            r.badReadback = true;
            r.reads = 0;
            assert(!ltrRestore(r, m, pending, saved));
            assert(pending && r.writes == 4 && r.reads == 6);
            r.badReadback = false;
            assert(!ltrRestore(r, m, pending, saved));
            assert(pending && r.writes == 7);
            r.value = 8;
            ltrArm(r, m, pending, saved, halt);
            assert(pending && saved == 1 && halt == (1 | m) && r.writes == 7);
            r.value = 8 | m;
            r.drop = 9;
            assert(ltrRestore(r, m, pending, saved));
            assert(!pending && r.value == 8 && r.writes == 10);
            pending = true;
            assert(ltrRestore(r, m, pending, saved));
            assert(!pending && r.writes == 10);
        """)

    def test_ltr_identity(self):
        self.policy("""
            assert(flmhBoardMatch(0x7e028086, 0x3e7119e5));
            assert(!flmhBoardMatch(0x7e028086, 0x3e7219e5));
            assert(!flmhBoardMatch(0x7e038086, 0x3e7119e5));
            constexpr unsigned mask = 1u << 25;
            assert(flmhPmcMatch(true, 0xaa, mask, 0xfe00193c, 32, 8197));
            assert(!flmhPmcMatch(false, 0xaa, mask, 0xfe00193c, 32, 8197));
            assert(!flmhPmcMatch(true, 0xba, mask, 0xfe00193c, 32, 8197));
            for (unsigned m : {0u, 1u << 24, mask | 1u})
                assert(!flmhPmcMatch(true, 0xaa, m, 0xfe00193c, 32, 8197));
            for (uint64_t addr : {0ULL, 0xfe00293cULL, 0xfe001940ULL, 0x1fe00193cULL})
                assert(!flmhPmcMatch(true, 0xaa, mask, addr, 32, 8197));
            assert(!flmhPmcMatch(true, 0xaa, mask, 0xfe00193c, 64, 8197));
            for (uint64_t hz : {0ULL, 8192ULL, 8196ULL, 8198ULL, 32768ULL, 0x100002005ULL})
                assert(!flmhPmcMatch(true, 0xaa, mask, 0xfe00193c, 32, hz));
            assert(flmhLinkReady(true, true, true, 2, 2));
            assert(!flmhLinkReady(false, true, true, 2, 2));
            assert(!flmhLinkReady(true, false, true, 2, 2));
            assert(!flmhLinkReady(true, true, false, 2, 2));
            assert(!flmhLinkReady(true, true, true, 1, 2));
        """)

    def test_mtl_read_only_policy(self):
        self.policy("""
            assert(flmhSoc(0x7e7f, 0xfe000000, 0xfe00193c));
            assert(!flmhSoc(0x7e7f, 0xfe001000, 0xfe00193c));
            assert(!flmhSoc(0x7ecf, 0xfe000000, 0xfe00193c));
            assert(flmhRange(0x4019288000ULL, 0x4000));
            assert(flmhIoe(0x7ecf, 0xfe100000));
            for (unsigned id : {0u, 0xffffu, 0x7ebfu, 0x7e7fu})
                assert(!flmhIoe(id, 0xfe100000));
            for (uint64_t base : {0ULL, ~0ULL, 0x1000ULL, 0xfe100008ULL, 0xfe000000ULL,
                                  0xfe001000ULL, 0xfffff000ULL, 0xffffffffffffff00ULL,
                                  0x10000000000ULL, 0xfffffff000ULL})
                assert(!flmhIoe(0x7ecf, base));
            assert(!flmhRange(0xfe100000, 0) && !flmhRange(0xfe100000, ~0ULL));
            assert(flmhHalfUs(0xfffffffe, 1) == 183);
            assert(flmhValid(2, 2, 100, 183));
            assert(!flmhValid(2, 0, 100, 183) && !flmhValid(~0u, 2, 100, 183));
            assert(!flmhValid(2, 2, 90, 183) && !flmhValid(2, 2, 61ULL << 31, 0));
            uint8_t bytes[10] = {};
            assert(!strcmp(flmhUngated(false, bytes, 3), "XHCI"));
            assert(!strcmp(flmhUngated(false, bytes, 51), "CNVI"));
            assert(!strcmp(flmhUngated(true, bytes, 73), "PMC_1"));
            assert(!flmhUngated(true, bytes, 74) && !flmhUngated(true, bytes, 80));
            assert(!flmhUngated(false, bytes, 24) && !flmhUngated(false, bytes, 64));
            bytes[0] = 8;
            assert(!flmhUngated(false, bytes, 3));
        """)


class Upgrade0113AndMatrixTests(unittest.TestCase):
    def test_0113_lock_and_patch_invariants(self):
        lock = json.loads((LAB.parent / "dependencies.lock.json").read_text())
        self.assertEqual(lock["S0ix"]["revision"], "4b3e342585c18b82c15027a96f49255f0272a3fb")
        self.assertEqual(lock["S0ix"]["version"], "0.11.3")
        self.assertEqual(build.VERSION, lock["S0ix"]["version"])
        self.assertEqual(build.PATCH_SHA, lock["S0ix"]["patch_sha256"])
        self.assertIn("0.11.3", stage.KEXT["Comment"])
        patch_text = build.PATCH.read_text()
        self.assertEqual(hashlib.sha256(build.PATCH.read_bytes()).hexdigest(), build.PATCH_SHA)
        for marker in (
            "flmhBoardMatch", "flmhPmcMatch", "flmhPepdMatch", "FlmhDumpGuard",
            "15b7:5017 SN740 D0 pre-notify", "s0ixl12noclkpm", "base == 0x04",
            "pciDumpMask", "setupSata();", "sataSlumberSleep();", "sataSleep();",
            "pmeWake();", "sataEarlyWake();", "publishSata();",
        ):
            self.assertIn(marker, patch_text)

    def test_0113_diagnostic_parsers_and_checks(self):
        pme_none = "none of 17 bus-0 functions had PME_Status set at wake"
        self.assertEqual(parse_pme_status(pme_none), dict(scanned=17, count=0, sources=[]))
        pme_hit = (
            "00:14.0 8086:7e7d (PMCSR 0x8003 at wake, 0x0003 at sleep: D3, PME_En 1); "
            "00:1f.3 8086:7e28 (PMCSR 0x8100 at wake, 0x8100 at sleep: D0, PME_En 1, already set at sleep)"
        )
        parsed_pme = parse_pme_status(pme_hit)
        self.assertEqual(parsed_pme["count"], 2)
        self.assertEqual(parsed_pme["sources"][0]["bdf"], "00:14.0")
        self.assertFalse(parsed_pme["sources"][0]["already_set_at_sleep"])
        self.assertTrue(parsed_pme["sources"][1]["already_set_at_sleep"])
        self.assertIsNone(parse_pme_status("malformed PME line"))

        self.assertEqual(parse_ec_replay("#2: 3 methods, 0 failed"),
                         dict(sleep=2, methods=3, failed=0, drain_incomplete=False))
        self.assertTrue(parse_ec_replay("#2: 1 methods, 0 failed, drain incomplete")["drain_incomplete"])
        self.assertEqual(parse_ec_replay("#1: 3 methods, 1 failed")["failed"], 1)
        self.assertIsNone(parse_ec_replay("bad ec replay"))

        tpm_ok = ("-s0ixtpmidle at start: CRB 0xfed40040 (CRB); LOC_STATE 0x83 -> 0x81, "
                  "CTRL_STS 0x0 -> 0x2; go idle done, locality relinquished")
        self.assertTrue(parse_tpm_crb(tpm_ok)["ok"])
        tpm_no_crb = ("TPM2 table: control area 0x0, start method 7 (CRB): "
                      "no CRB to release (PTT off, or a discrete TPM)")
        self.assertEqual(parse_tpm_crb(tpm_no_crb)["state"], "no_crb")
        tpm_err = ("-s0ixtpmidle at start: CRB 0xfed40040 (CRB); LOC_STATE 0x83 -> 0x83, "
                   "CTRL_STS 0x0 -> 0x1 (TPM error bit); go idle timed out, relinquish timed out")
        self.assertFalse(parse_tpm_crb(tpm_err)["ok"])

        self.assertEqual(parse_ish_status("00:13.0 8086:02fc: ready (-s0ixishpm, rid=0x1, FWSTS 0x00000001, PMCSR 0x0000)")["bdf"], "00:13.0")
        self.assertEqual(parse_ish_status("00:12.0 8086:51fc: ISHTP suspend ack=1, FWSTS 0x00000001->0x00000002, PMCSR D0(0x0000)")["state"], "suspended")
        self.assertEqual(parse_ish_status("no unbound Intel ISH function at 00:12.0 / 00:13.0")["state"], "absent")

        sata_line = (
            "00:17.0 8086:a0d3: CAP 0xc734ff00 (SALP yes), CAP2 0x0000003c (DevSleep yes, aggressive yes), PI 0x01; "
            "port 0: sleep DevSleep (SSTS 0x833) halt DevSleep (SSTS 0x833) wake (before I/O) DevSleep (SSTS 0x833) awake active (SSTS 0x133), "
            "PxCMD ALPE 1 ASP 1, PxSCTL IPM-disallowed 0x0, PxDEVSLP 0x13880003 (DSP 1, ADSE 1, DITO 625 ms x (DM 15 + 1) = 10000 ms idle, MDAT 10); "
            "controller at wake (before I/O): D0 (PMCSR 0x0008), Command 0x0000 (memory decoding off), CAP 0xc734ff00, BAR5 0xfe020000 (decoding off: enabled for this read only, Command restored), GHC 0x80000002, port 0 SSTS 0x833 CMD 0x0c004017 DEVSLP 0x13880003"
        )
        parsed_sata = parse_sata_link_pm(sata_line)
        self.assertEqual(parsed_sata["bdf"], "00:17.0")
        self.assertEqual(parsed_sata["ports"][0]["halt_ipm"], "DevSleep")
        self.assertEqual(parsed_sata["ports"][0]["effective_dito_ms"], 10000)
        self.assertFalse(parsed_sata["wake_controller"]["bar5_reset"])

        devslp_ok = "port 0: left DevSleep (SSTS 0x133) in 98400 us"
        devslp_fail = "port 0: link not back after 500 ms, left to the driver (SSTS 0x833)"
        self.assertTrue(parse_sata_devslp_exit(devslp_ok)[0]["ok"])
        self.assertFalse(parse_sata_devslp_exit(devslp_fail)[0]["ok"])

        good = automatic_sample()
        good.update(
            kext_version="0.11.3",
            hibernation_resume=False,
            pme_status_at_wake=pme_none,
            pme_wake_sources=parse_pme_status(pme_none),
            ec_replay_result="#1: 2 methods, 0 failed",
            ec_replay=parse_ec_replay("#1: 2 methods, 0 failed"),
            tpm_crb=tpm_ok,
            tpm_status=parse_tpm_crb(tpm_ok),
            sata=dict(link_pm=sata_line, parsed_link_pm=parsed_sata,
                      devslp_exit=devslp_ok, parsed_devslp_exit=parse_sata_devslp_exit(devslp_ok)),
        )
        self.assertEqual(check(good), [])
        self.assertIn("hibernation_resume", check(dict(good, hibernation_resume=True)))
        self.assertIn("pme_status_at_wake", check(dict(good, pme_status_at_wake="bad")))
        self.assertIn("pme_status_at_wake", check(dict(good, pme_wake_sources={"count": 9})))
        self.assertIn("ec_replay_result", check(dict(good, ec_replay_result="#1: 1 methods, 1 failed",
                                                     ec_replay=parse_ec_replay("#1: 1 methods, 1 failed"))))
        self.assertIn("ec_replay_result", check(dict(good, ec_replay_result="#1: 1 methods, 0 failed, drain incomplete",
                                                     ec_replay=parse_ec_replay("#1: 1 methods, 0 failed, drain incomplete"))))
        self.assertIn("tpm_crb", check(dict(good, tpm_crb=tpm_err, tpm_status=parse_tpm_crb(tpm_err))))
        self.assertIn("sata", check(dict(good, sata=dict(link_pm=sata_line, devslp_exit=devslp_fail))))

        # Hibernation resume in collect.normalize must clear interval_valid.
        window = dict(sleep_epoch=100, wake_epoch=340, seconds=240, sleep_count=1,
                      darkwakes=0, clamshell_sleep=False, lid_open_wake=False, rtc_wake=True,
                      wake_reason="Wake from Deep Idle due to RTC (Alarm)")
        driver = {"Sleep count": 1, "Last DSM entry/exit": True, "Last residency us": 0,
                  "Last cycle resumed from hibernation": True,
                  "PME status at wake": pme_none, "EC replay result": "#1: 0 methods, 0 failed"}
        norm = collect.normalize(driver, window, False, {"pci": "15b7:5017"}, version="0.11.3")
        self.assertFalse(norm["interval_valid"])
        self.assertTrue(norm["hibernation_resume"])
        self.assertEqual(norm["kext_version"], "0.11.3")

    def test_multi_round_rtc_matrix_and_compare(self):
        log = "\n".join((
            "2026-12-24 20:00:00 +0800 Sleep Entering Sleep state due to 'Software Sleep'",
            "2026-12-24 20:04:00 +0800 Wake Wake from Deep Idle due to RTC (Alarm)",
            "2026-12-24 20:06:00 +0800 Sleep Entering Sleep state due to 'Software Sleep'",
            "2026-12-24 20:10:00 +0800 Wake Wake from Deep Idle due to RTC (Alarm)",
        ))
        windows = collect.intervals(log, 0)
        self.assertEqual(len(windows), 2)
        self.assertTrue(all(w["rtc_wake"] and not w["clamshell_sleep"] for w in windows))

        def rtc_cycle(num, start, secs, slp_pct=98.0, pc10=99, pme="none of 17 bus-0 functions had PME_Status set at wake"):
            tile_s = tile_sample(97)
            tile_s["generation"] = num
            tile_i = tile_sample(96)
            tile_i["generation"] = num
            w = dict(sleep_epoch=start, wake_epoch=start + secs, seconds=secs, sleep_count=num,
                     darkwakes=0, clamshell_sleep=False, lid_open_wake=False, rtc_wake=True,
                     wake_reason="Wake from Deep Idle due to RTC (Alarm)")
            drv = {
                "Sleep count": num, "Last DSM entry/exit": True,
                "Last residency us": int(slp_pct * secs * 10000),
                "Total residency us": int(slp_pct * secs * 10000 * num),
                "Last cycle resumed from hibernation": False,
                "Last wake source": "PM1 RTC_STS",
                "PME status at wake": pme,
                "EC replay result": f"#{num}: 1 methods, 0 failed",
                "Last C-state percent": {"PC10": pc10},
                "Last SOC-M S0i2.1 percent": 97, "Last IOE-P S0i2.1 percent": 96,
                "Last SOC-M diagnostics": tile_s, "Last IOE-P diagnostics": tile_i,
                "PCI-PM L1.2 last sleep": (
                    f"#{num} D0 verified, CTL1/2 vs post-write: SleepAction unchanged, "
                    "WakeAction unchanged, preRestore unchanged EP 00000001/00000002->00000001/00000002, "
                    "restore: D0 restored"
                ),
            }
            return collect.normalize(drv, w, False, {"pci": "15b7:5017"}, version="0.11.3")

        with tempfile.TemporaryDirectory(prefix="matebook14-native-s0ix-") as tmp:
            path = Path(tmp) / "rtc-matrix.json"
            collect.append_matrix(path, rtc_cycle(1, 1000, 240, 97.5, 98), label="run-a",
                                  wake_mode="rtc", expected_cycles=2, min_duration_seconds=60,
                                  boot_args="-s0ixlpssd3 -s0ixecfilter -s0ixtpmidle", forbid_new_pme=True)
            matrix_a = collect.append_matrix(path, rtc_cycle(2, 1400, 240, 98.5, 99))
            report = check_matrix(matrix_a, expected_version="0.11.3")
            self.assertTrue(report["passed"], report)
            self.assertEqual(report["summary"]["passed_cycles"], 2)
            self.assertEqual(report["summary"]["avg_slp_s0_pct"], 98.0)
            self.assertEqual(report["summary"]["total_darkwakes"], 0)

            # Reject version mismatch, short sleep, duplicate cycle, overlap, unexpected new PME.
            self.assertIn("kext_version", check_matrix(matrix_a, expected_version="0.10.0")["missing_or_failed"])
            bad_short = deepcopy(matrix_a)
            bad_short["cycles"][1] = rtc_cycle(2, 1400, 30)
            self.assertIn("min_duration", check_matrix(bad_short)["cycle_issues"][0]["issues"])

            bad_dup = deepcopy(matrix_a)
            bad_dup["cycles"][1] = rtc_cycle(1, 1400, 240)
            self.assertIn("cycle_order", check_matrix(bad_dup)["cycle_issues"][0]["issues"])

            bad_overlap = deepcopy(matrix_a)
            bad_overlap["cycles"][1] = rtc_cycle(2, 1100, 240)
            self.assertIn("interval_overlap", check_matrix(bad_overlap)["cycle_issues"][0]["issues"])

            bad_pme = deepcopy(matrix_a)
            bad_pme["cycles"][1] = rtc_cycle(
                2, 1400, 240,
                pme="00:14.0 8086:7e7d (PMCSR 0x8003 at wake, 0x0003 at sleep: D3, PME_En 1)",
            )
            self.assertIn("unexpected_pme_wake", check_matrix(bad_pme)["cycle_issues"][0]["issues"])

            # A/B comparison across boot-args.
            matrix_b = deepcopy(matrix_a)
            matrix_b["label"] = "run-b"
            matrix_b["boot_args"] = "-s0ixlpssd3 -s0ixecfilter -s0ixtpmidle -s0ixl12 -s0ixl12noclkpm"
            matrix_b["cycles"][0] = rtc_cycle(1, 1000, 240, 99.0, 99)
            matrix_b["cycles"][1] = rtc_cycle(2, 1400, 240, 99.0, 100)
            cmp = compare_matrices(matrix_a, matrix_b)
            self.assertEqual(cmp["deltas"]["avg_slp_s0_pct"], 1.0)
            self.assertEqual(cmp["boot_args_only_in_b"], ["-s0ixl12", "-s0ixl12noclkpm"])
            self.assertEqual(cmp["boot_args_only_in_a"], [])
