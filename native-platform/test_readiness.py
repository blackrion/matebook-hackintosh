# SPDX-License-Identifier: MIT
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from acpi import verify_minimal_set as minimal
from power.idle_window import differences
from usb_manifest import verify_stack_bundle as stack


class Window(unittest.TestCase):
    def test_same_cpu_only_and_reset(self):
        a = dict(boot="boot", pc2=20, pc3=0, vbl_miss=2, vbl_checked=10,
                 color_unhandled=0, fallback_wakeups=1, missed_irq=0)
        b = dict(a, pc2=1, vbl_checked=18, vbl_miss=4)
        start = dict(cores={"2": dict(cc6=4, cc7=20)}, assertions={"PreventSystemSleep": 1})
        end = dict(cores={"2": dict(cc6=5, cc7=0), "4": dict(cc6=5, cc7=6)},
                   assertions={"PreventSystemSleep": 0})
        d = differences(dict(start=a, end=b), start, end)
        self.assertEqual(d["display"]["miss_fraction"], .25)
        self.assertEqual(d["core_ticks"]["2"], dict(cc6=1, cc7=None))
        self.assertIsNone(d["core_ticks"]["4"]["cc6"])
        self.assertIsNone(d["package_ticks"]["pc2"])
        self.assertEqual(d["package_ticks"]["pc3"], 0)
        self.assertEqual(d["assertions"]["PreventSystemSleep"], -1)
        b["boot"] = "other"
        self.assertIsNone(differences(dict(start=a, end=b), start, end))


class Minimal(unittest.TestCase):
    def setUp(self):
        with patch.object(minimal, "compile_table", return_value={"status": "PASS"}):
            report = minimal.audit()
        self.assertTrue(report["valid"])
        self.tables = report["kept"].copy()
        for name, row in report["removed"].items():
            path = row["path"]
            self.tables[name] = dict(minimal.parse((minimal.ACPI/path).read_text()), group="C", path=path)

    def test_external_does_not_prove_closure(self):
        for symbol in ("_SB_.BAD0", next(iter(self.tables["BTMP"]["definitions"]))):
            self.tables["BAT0"]["external"][symbol] = "DeviceObj"
            self.assertFalse(minimal.verify(self.tables)["valid"])
            del self.tables["BAT0"]["external"][symbol]

    def test_no_compiler(self):
        self.tables["TPDX"]["iasl"] = dict(status="SKIPPED")
        self.assertFalse(minimal.verify(self.tables)["valid"])

    def test_missing_method(self):
        del self.tables["TPDX"]["definitions"][minimal.TP+"._DSM"]
        self.assertFalse(minimal.verify(self.tables)["valid"])


class Staging(unittest.TestCase):
    def test_isolated_diagnostic_keys(self):
        for image, keys in stack.DIAGNOSTICS.items():
            exe = self.root/image
            exe.write_bytes(b"\0".join(k.encode() for k in keys))
            with self.assertRaisesRegex(ValueError, keys[-1]):
                stack.diagnostic_keys(exe)
            exe.write_bytes(exe.read_bytes()+b"\0")
            self.assertEqual(stack.diagnostic_keys(exe), keys)

    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root = Path(td.name)
        lines = []
        names = ["REVIEW.txt"]
        for driver in ("FLMHTouchpad", "FLMHKeyboard"):
            names.extend(driver+".kext/Contents/"+part for part in
                         ("Info.plist", "MacOS/"+driver, "_CodeSignature/CodeResources"))
        for name in names:
            path = self.root/name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"sample")
            lines.append(hashlib.sha256(b"sample").hexdigest()+"  ./"+name+"\n")
        self.sums = self.root/"SHA256SUMS"
        self.sums.write_text("".join(lines))
        stack.manifest(self.root, "input")

    def test_current_tier_source(self):
        from scripts.verify_native_all import check_sources
        import shutil
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)/"native-input-usb-stage-isolated"
            shutil.copytree(self.root, root)
            digest = stack.manifest(root, "input")
            plan = dict(input_manifest_sha256=digest)
            sums = {"Kexts/"+line[68:]: line[:64] for line in self.sums.read_text().splitlines()
                    if ".kext/" in line}
            self.assertEqual(check_sources(1, plan, sums, root.parent), {"input": digest})
            with self.assertRaisesRegex(ValueError, "stale"):
                check_sources(1, {}, sums, root.parent)
            sums[next(iter(sums))] = "0"*64
            with self.assertRaisesRegex(ValueError, "payload"):
                check_sources(1, plan, sums, root.parent)

    def test_missing_packages(self):
        ok, text = stack.audit(self.root)
        self.assertFalse(ok)
        self.assertEqual(text.count("| 阻断 |"), 4)

    def test_disabled_gate(self):
        review = self.root/"REVIEW.txt"
        for header in ("START=1", "missing", "START=0 START=1"):
            review.write_text(header)
            with self.assertRaisesRegex(ValueError, "requires START=0"):
                stack.gate(self.root, "kext")
        header = "OFFLINE ONLY | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=0 | FLMH_KBD_ALLOW_START=0"
        for bad in (header.split(" | FLMH_KBD")[0], header[:-1]+"1", header.replace("INPUT_ALLOW_START=0", "INPUT_ALLOW_START=1")):
            review.write_text(bad)
            with self.assertRaisesRegex(ValueError, "requires START=0"):
                stack.gate(self.root, "input")
        review.write_text(header)
        with patch.object(stack, "command", return_value="__ZN11IOPCIDevice9metaClassE"):
            with self.assertRaisesRegex(ValueError, "active input"):
                stack.gate(self.root, "input")
        with patch.object(stack, "command", return_value=""):
            with self.assertRaisesRegex(ValueError, "disabled stub"):
                stack.gate(self.root, "input")
        review.write_text("START=0")
        with self.assertRaisesRegex(ValueError, "dual-mode"):
            stack.gate(self.root, "platform")

    def test_isolated_platform_never_passes_default_gate(self):
        (self.root/"REVIEW.txt").write_text(
            "OFFLINE ONLY | 25G342 x86_64 | FLMH_NATIVE_ALLOW_START=1\n")
        with self.assertRaisesRegex(ValueError, "requires START=0"):
            stack.gate(self.root, "platform")

    def test_unlisted_legacy(self):
        (self.root/"VoodooI2C.kext").mkdir()
        with self.assertRaises(ValueError):
            stack.manifest(self.root, "input")

    def test_tampered(self):
        (self.root/"REVIEW.txt").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
            stack.manifest(self.root, "input")

    def test_incomplete_and_traversal(self):
        lines = self.sums.read_text().splitlines(True)
        for text in ("".join(lines[1:]), "".join(lines+lines), "".join(lines).replace("./", "../")):
            self.sums.write_text(text)
            with self.assertRaises(ValueError):
                stack.manifest(self.root, "input")

    def test_symlink(self):
        path = self.root/"REVIEW.txt"
        path.unlink()
        path.symlink_to(self.sums)
        with self.assertRaises(ValueError):
            stack.manifest(self.root, "input")

    def test_xe_graphics_match_and_boot_scope(self):
        import plistlib
        info = plistlib.loads((Path(__file__).resolve().parents[1]/"native-kext/XeGraphics/Info.plist").read_bytes())
        with patch.object(stack, "libraries", return_value=info["OSBundleLibraries"]):
            stack.metadata("XeGraphics.kext", info, set(), set())
            with self.assertRaisesRegex(ValueError, "SystemKC"):
                stack.metadata("XeGraphics.kext", dict(info, OSBundleRequired="Root"), set(), set())
            match = info["IOKitPersonalities"]["XeGraphics"]
            for key, value in (("IOProbeScore", 80000), ("IOPCIClassMatch", "0x00000000&0x00000000"),
                               ("MetalPluginClassName", "MTLIOAccelDevice"), ("MetalPluginName", "OtherDriver")):
                with self.subTest(key=key), patch.dict(match, {key: value}), self.assertRaisesRegex(ValueError, "match"):
                    stack.metadata("XeGraphics.kext", info, set(), set())
            discovery = match["XeAppleGVAProbe"]["DiscoveryTypes"]
            with patch.dict(discovery, IOVARendererID="OSString"), self.assertRaisesRegex(ValueError, "match"):
                stack.metadata("XeGraphics.kext", info, set(), set())
            info["IOKitPersonalities"]["XeGraphics"].pop("IOPropertyMatch")
            with self.assertRaisesRegex(ValueError, "match"):
                stack.metadata("XeGraphics.kext", info, set(), set())

    def test_metal_principal_class(self):
        import plistlib
        path = Path(__file__).resolve().parents[1]/"native-kext/XeMTLDriver/Info.plist"
        info = plistlib.loads(path.read_bytes())
        stack.metadata("XeMTLDriver.bundle", info, set(), set())
        del info["NSPrincipalClass"]
        for invalid in (info, dict(info, NSPrincipalClass="MTLIOAccelDevice")):
            with self.assertRaisesRegex(ValueError, "principal class"):
                stack.metadata("XeMTLDriver.bundle", invalid, set(), set())

    def test_identity_legacy_and_matching(self):
        info = dict(CFBundleIdentifier="org.hacktion.XeVADriver", CFBundleExecutable="XeVADriver",
                    CFBundlePackageType="BNDL")
        ids = set()
        stack.metadata("XeVADriver.bundle", info, ids, set())
        with self.assertRaises(ValueError):
            stack.metadata("XeVADriver.bundle", info, ids, set())
        for extra in (dict(NSPrincipalClass="NVMTLDriver"), dict(IOKitPersonalities={"bad": {}}),
                      dict(OSBundleLibraries={"com.apple.kpi.bsd": "0"})):
            with self.assertRaises(ValueError):
                stack.metadata("XeVADriver.bundle", dict(info, **extra), set(), set())

    @patch.object(stack, "libraries", return_value={"com.apple.kpi.bsd": "25.6.0"})
    def test_collision_and_version(self, _libraries):
        import plistlib
        path = Path(__file__).resolve().parents[1]/"native-kext/XeFramebuffer/Info.plist"
        info = plistlib.loads(path.read_bytes())
        info["OSBundleLibraries"] = _libraries.return_value.copy()
        match = info["IOKitPersonalities"]["XeFramebuffer"]
        for key, value in (("IOProbeScore", 1000), ("IOPCIClassMatch", "0x00000000&0x00000000")):
            with self.subTest(key=key), patch.dict(match, {key: value}), self.assertRaisesRegex(ValueError, "match"):
                stack.metadata("XeFramebuffer.kext", info, set(), set())
        for category in (None, "IOAccelerator"):
            wrong = dict(match)
            if category is None:
                del wrong["IOMatchCategory"]
            else:
                wrong["IOMatchCategory"] = category
            with self.assertRaisesRegex(ValueError, "unexpected PCI/ACPI match"):
                stack.metadata("XeFramebuffer.kext", dict(info, IOKitPersonalities={"XeFramebuffer": wrong}),
                               set(), set())
        matches = {("IOPCIDevice", "0x7d558086", "IOAccelerator")}
        stack.metadata("XeFramebuffer.kext", info, set(), matches)
        with self.assertRaisesRegex(ValueError, "duplicate match"):
            stack.metadata("XeFramebuffer.kext", info, set(), matches)
        info["OSBundleLibraries"]["com.apple.kpi.bsd"] = "25.5.0"
        with self.assertRaisesRegex(ValueError, "KDK mismatch"):
            stack.metadata("XeFramebuffer.kext", info, set(), set())

    @patch.object(stack, "libraries", return_value={"com.apple.iokit.IOPCIFamily": "2.9"})
    def test_stage4d_pci_owner(self, libraries):
        self.assertIn("IOPCIFamily", stack.PROVIDERS["FLMHTouchpad"])
        ident = "org.hacktion.FLMHTouchpad"
        pci = dict(IOProviderClass="IOPCIDevice", IOPCIPrimaryMatch="0x7e788086",
                   CFBundleIdentifier=ident, IOClass="FLMHLpss")
        info = dict(CFBundleIdentifier=ident, CFBundleExecutable="FLMHTouchpad",
                    CFBundlePackageType="KEXT", IOKitPersonalities={"FLMHLpss": pci},
                    OSBundleLibraries=libraries.return_value)
        stack.metadata("FLMHTouchpad.kext", info, set(), set())
        with self.assertRaisesRegex(ValueError, "KDK mismatch"):
            stack.metadata("FLMHTouchpad.kext", dict(info, OSBundleLibraries={}), set(), set())
        info["IOKitPersonalities"]["FLMHTouchpad"] = dict(IONameMatch="PNP0C50")
        with self.assertRaisesRegex(ValueError, "unexpected PCI"):
            stack.metadata("FLMHTouchpad.kext", info, set(), set())


class FullAudit(unittest.TestCase):
    def test_tier2e_policy(self):
        from scripts.verify_native_all import check_2e
        rows = [dict(Enabled=True, BundlePath=n+".kext") for n in ("IntelHybridCores", "S0ixStandby")]
        config = dict(Kernel=dict(Add=rows))
        check_2e(config)
        for name in ("CpuTscSync", "CPUFriend", "CPUFriendDataProvider", "NVMeFix"):
            rows.append(dict(Enabled=True, BundlePath=name+".kext"))
            with self.assertRaisesRegex(ValueError, "retired"):
                check_2e(config)
            rows[-1]["Enabled"] = False
            check_2e(config)
        rows[0]["Enabled"] = False
        with self.assertRaisesRegex(ValueError, "missing"):
            check_2e(config)

    def test_config_simulation(self):
        from scripts.verify_native_all import simulate_oc
        import test_oc_config
        for tier in (1, 2, 3):
            fixture = test_oc_config.Config()
            self.addCleanup(fixture.doCleanups)
            fixture.fixture(tier)
            before = test_oc_config.snapshot(fixture.root)
            result = simulate_oc(tier, fixture.stage)
            self.assertEqual(result["status"], "passed", result)
            self.assertFalse(result["live_boot_verified"])
            self.assertEqual(before, test_oc_config.snapshot(fixture.root))
            (fixture.stage/"unlisted").touch()
            self.assertEqual(simulate_oc(tier, fixture.stage)["status"], "failed")

    def test_tool_results(self):
        from scripts import verify_native_all as audit
        with patch.object(audit, "step") as step:
            step.return_value = dict(status="passed", output='{"warnings":0,"results":[]}')
            result = audit.check_command("analyzer", ["sa"], 10)
            self.assertEqual(result["metrics"], {"warnings": 0})
            step.return_value = dict(status="passed", output="bad")
            self.assertEqual(audit.check_command("ast", [], 1)["status"], "failed")
            step.return_value = dict(status="passed", output="197 compile commands (168 native)\n")
            self.assertEqual(audit.check_command("cdb", [], 1)["metrics"], dict(commands=197, native=168))
            step.return_value = dict(status="timeout", limit_s=1)
            self.assertEqual(audit.check_command("cdb", [], 1)["status"], "timeout")
