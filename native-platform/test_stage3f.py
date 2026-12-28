# SPDX-License-Identifier: MIT
import importlib.util
from pathlib import Path
import plistlib
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from power import blockers
from power.power_audit import CLASS, CHILDREN
from scripts.ledger import rules
from usb_manifest import boot_plan


class Policy(unittest.TestCase):
    def test_kdk_requires_both_export_and_kpi(self):
        path = Path(__file__).parent/"flmh-trim/verify.py"
        spec = importlib.util.spec_from_file_location("flmh_verify", path)
        verify = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(verify)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            system = root/"System/Library"
            (system/"CoreServices").mkdir(parents=True)
            (system/"CoreServices/SystemVersion.plist").write_bytes(
                plistlib.dumps(dict(ProductBuildVersion="25G342")))
            providers = {}
            for name in ("BSDKernel", "IOKit", "Mach", "Libkern"):
                folder = system/"Extensions/System.kext/PlugIns"/(name+".kext")
                folder.mkdir(parents=True)
                providers[name] = "25"
                (folder/"Info.plist").write_bytes(plistlib.dumps(
                    dict(CFBundleIdentifier=name, CFBundleVersion="25")))
            (root/"Info.plist").write_bytes(plistlib.dumps(dict(OSBundleLibraries=providers)))
            def symbols(*args):
                return "_both _kernel" if args[-1].name == "kernel" else "_both _kpi"
            with patch.object(verify, "run", side_effect=symbols):
                verify.kdk_check(root, {"_both"}, root/"MacOS/test")
                for symbol in ("_kernel", "_kpi", "_unknown"):
                    with self.assertRaisesRegex(SystemExit, "missing kernel/KPI"):
                        verify.kdk_check(root, {symbol}, root/"MacOS/test")

    def test_host(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/"sim"
            src = Path(__file__).parent/"flmh-trim/sim.cpp"
            for mode in (0, 1):
                subprocess.run(["/usr/bin/clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                f"-DFLMH_NATIVE_ALLOW_START={mode}", src, "-o", exe], check=True, timeout=20)
                subprocess.run([exe], check=True, timeout=5)


class Blockers(unittest.TestCase):
    def test_no_privileged_path(self):
        with patch.object(subprocess, "check_output") as call:
            blockers.read("/usr/sbin/sysctl", "-n", "kern.sched")
            self.assertEqual(call.call_args.kwargs["env"]["PATH"], "/var/empty")

    def test_live_context(self):
        replies = {"assertions": b"pid 7(caffeinate): [a] 00:01 PreventSystemSleep named: tool\n"
                                 b"pid 8(powerd): [b] 00:01 ExternalMedia named: disk",
                   "batt": b"Now drawing from 'AC Power'",
                   "custom": b"Battery Power:\n sleep 2\nAC Power:\n sleep 0\n"}
        with patch.object(blockers, "read", side_effect=lambda tool, op, key=None: replies[key] if key else b" SleepDisabled 1\n") as read:
            ctx = blockers.live()
        self.assertEqual([c.args for c in read.call_args_list], [("/usr/bin/pmset", "-g", k) for k in replies]+[("/usr/bin/pmset", "-g")])
        self.assertEqual(ctx["caffeinate"], [dict(pid=7, kind="PreventSystemSleep")])
        self.assertEqual(ctx["other_processes"][0]["process"], "powerd")
        self.assertEqual(ctx["profiles"][ctx["power"]]["sleep"], 0)
        self.assertEqual(ctx["SleepDisabled"], 1)

    def test_process_wakeups(self):
        a = {(1, 10): (2, 7), (2, 20): (0, 0), (3, 30): (7, 9)}
        b = {(1, 10): (3, 12), (2, 21): (999, 999), (3, 30): (0, 1)}
        rates = blockers.wake_rates(a, b, 2)
        self.assertEqual((rates["matched"], rates["interrupt_per_s"], rates["pkg_idle_per_s"]), (1, 2.5, 0.5))
        self.assertIsNone(blockers.wake_rates({}, b, 2)["interrupt_per_s"])

    def test_context(self):
        self.assertIsNone(blockers.historical(None)["caffeinate"])
        with self.assertRaises(ValueError):
            blockers.historical("../other")
        self.assertEqual(blockers.assertions(
            "pid 9(caffeinate): [a] 03:04:05 PreventSystemSleep named: tool\n"
            "pid 1(other): [a] 03:04:05 PreventSystemSleep named: caffeinate"),
            [dict(pid=9,kind="PreventSystemSleep")])

    def test_absent_not_zero(self):
        self.assertEqual(blockers.fields("dc_requested=0 p_ia=317mW", "requested dc_requested p_ia"),
                         dict(requested=None, dc_requested=0, p_ia=317))

    def test_package_progress(self):
        deep = dict.fromkeys("pc3 pc6 pc7 pc8 pc9 pc10".split(), 0)
        self.assertEqual(blockers.deep_progress(dict(deep, pc2=1)), "no_progress")
        self.assertEqual(blockers.deep_progress(dict(deep, pc7=None)), "unknown")
        self.assertEqual(blockers.deep_progress(dict(deep, pc7=None, pc10=1)), "observed")

    def test_inventory(self):
        owner = dict(Owner="com.apple.usb.externaldevice.14100000", Level=255)
        usb = {CLASS:"IOUSBHostDevice", "locationID":0x14100000, "SuspendSupported":False}
        pci = {CLASS:"IOPCIDevice", "pci-aspm-default":0, "L1SS":False}
        root = {"DriverPMAssertionsDetailed":[owner, dict(owner, Level=0)], CHILDREN:[pci, usb, usb]}
        c = blockers.inventory([root])
        self.assertEqual(c["exposed"], dict(ASPM=1,L1SS=1,pm=0))
        self.assertEqual([o["matches"] for o in c["active_usb"]], [2])
        self.assertEqual(c["usb"][0]["selective_suspend"], "unknown")


class BootPlan(unittest.TestCase):
    def test_ledger(self):
        mapping = rules()
        rows = boot_plan.ledger(mapping)
        self.assertEqual(len(rows), 27)
        self.assertEqual(sum("停用" in r["action"] for r in rows), 11)
        del mapping["com.flmh.FLMHPlatform"]
        with self.assertRaises(ValueError):
            boot_plan.ledger(mapping)

    def test_unmapped(self):
        mapping = rules()
        mapping["test.unknown"] = mapping.pop("com.nullmoth.NMXAccel")
        with self.assertRaises(ValueError):
            boot_plan.ledger(mapping)

    def test_closed(self):
        with patch.object(boot_plan, "module", side_effect=lambda group:
                          dict(stage=dict(status="not_staged_in_tmp"), source="checked")):
            for group in boot_plan.SCRIPTS:
                row = boot_plan.gates(group)
                self.assertFalse(row["boot_allowed"])
                self.assertIsNone(row["staged_start"])
                if group in boot_plan.GATES:
                    self.assertEqual(row["default_start"], 0)

    def test_invalid_closure(self):
        with patch.object(boot_plan, "audit", return_value=dict(valid=False,errors=["missing"])):
            with self.assertRaisesRegex(ValueError,"missing"):
                boot_plan.plan()
