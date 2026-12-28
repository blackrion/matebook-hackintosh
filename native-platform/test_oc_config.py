# SPDX-License-Identifier: MIT
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest

from usb_manifest import audit_oc_config as oc
from usb_manifest.verify_stack_bundle import DIAGNOSTICS

BASE = Path(__file__).resolve().parent


def snapshot(root):
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


def bundle(root, name, ident, deps=()):
    stem = Path(name).stem
    path = root/"Kexts"/name/"Contents"
    (path/"MacOS").mkdir(parents=True)
    (path/"MacOS"/stem).write_bytes(stem.encode()+b"".join(k.encode()+b"\0" for k in DIAGNOSTICS.get(stem, ())))
    (path/"Info.plist").write_bytes(plistlib.dumps(dict(CFBundleIdentifier=ident,
        CFBundleExecutable=stem, OSBundleLibraries=dict.fromkeys(deps, "1.0"))))
    return dict(Enabled=True, BundlePath=name, Arch="x86_64", PlistPath="Contents/Info.plist",
                ExecutablePath="Contents/MacOS/"+stem)


class Config(unittest.TestCase):
    def fixture(self, tier=1):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.stage = self.root/"stage"
        self.efi = self.root/"EFI/OC"
        self.tier = tier
        (self.stage/"ACPI").mkdir(parents=True)
        for name in oc.TABLES:
            (self.stage/"ACPI"/name).write_bytes(name.encode())
        hashes = {Path(k).name: v for k, v in snapshot(self.stage).items()}
        entries = {}
        for group in ("input", "platform", "kext")[:tier]:
            for name in oc.PACKAGES[group]:
                if name.endswith(".kext"):
                    entries[name] = bundle(self.stage, name, "org.hacktion."+Path(name).stem)
        plan = dict(tier=tier, kernel_enable=entries, acpi_enable=hashes, acpi_disable=sorted(oc.OFF))
        (self.stage/f"TIER{tier}_MANIFEST.json").write_text(json.dumps(plan))
        (self.stage/"SHA256SUMS").write_text("".join(f"{v}  {k}\n" for k, v in snapshot(self.stage).items()))
        for folder in ("Kexts", "ACPI"):
            shutil.copytree(self.stage/folder, self.efi/folder)
        self.rows = list(entries.values())
        for name, ident in oc.KEEP.items():
            if tier == 1 or (tier == 2 and name.startswith("IntelXe")):
                self.rows.append(bundle(self.efi, name+".kext", ident))
        self.tables = [dict(Path=k, Enabled=True) for k in hashes]
        self.tables.append(dict(Path="SSDT-BTMP.aml", Enabled=False))
        self.rows.append(dict(BundlePath="VoodooI2C.kext", Enabled=False))

    def check(self, error=None, args=""):
        config = self.efi/"config.plist"
        config.write_bytes(plistlib.dumps(dict(ACPI=dict(Add=self.tables), Kernel=dict(Add=self.rows),
            NVRAM=dict(Add={"7C436110-AB2A-4BBB-A880-FE41995C9F82": {"boot-args": args}})),
                                          fmt=plistlib.FMT_BINARY if self.tier == 2 else plistlib.FMT_XML))
        before = snapshot(self.root)
        result = subprocess.run([sys.executable, "-B", "-Werror", oc.__file__, "--tier", str(self.tier),
                                 "--config", config, "--efi-root", self.efi, "--stage-dir", self.stage],
                                capture_output=True, text=True)
        self.assertEqual(before, snapshot(self.root))
        self.assertEqual(result.returncode, int(error is not None), result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["valid"], error is None)
        if error:
            self.assertIn(error, result.stderr)
        if self.tier == 3:
            self.assertIn("未签收", result.stderr)
            self.assertTrue(report["warnings"])

    def test_all_tiers(self):
        for tier in (1, 2, 3):
            with self.subTest(tier=tier):
                self.fixture(tier)
                self.check()

    def test_old_epp_args(self):
        self.fixture(1)
        self.check(args="-flmhpm flmhpmepp=48")
        for tier in (2, 3):
            self.fixture(tier)
            self.check("旧平台 boot-args", "debug=0x100 flmhpmeppbat=128")

    def test_conflicts(self):
        for tier, name in [(1, "VoodooI2C"), (1, "Foo.kext/Contents/PlugIns/VoodooInput"),
                           (1, "VoodooPS2Controller"), (2, "FLMHPlatform"), (2, "VoodooGPIO"), (3, "IntelXeFB"),
                           (3, "NMXAccel"), (3, "NVRM"), (3, "VoodooGPIO")]:
            with self.subTest(name=name):
                self.fixture(tier)
                self.rows[-1].update(Enabled=True, BundlePath=name+".kext")
                self.check("冲突驱动")

    def test_missing_graphics(self):
        for tier, name in [(1, "IntelXe.kext"), (2, "IntelXeFB.kext")]:
            self.fixture(tier)
            self.rows = [r for r in self.rows if r["BundlePath"] != name]
            self.check("[FAIL] 要求启用 "+name)

    def test_acpi(self):
        self.fixture()
        self.tables[-1]["Enabled"] = True
        self.check("[FAIL] 要求停用 SSDT-BTMP")
        self.tables[-1]["Enabled"] = False
        self.tables[0]["Enabled"] = False
        self.check("未启用")

    def test_missing_and_modified(self):
        for path in ("ACPI/SSDT-BAT0.aml", "Kexts/FLMHKeyboard.kext/Contents/MacOS/FLMHKeyboard",
                     "Kexts/FLMHTouchpad.kext/Contents/Info.plist"):
            self.fixture()
            file = self.efi/path
            file.write_bytes(file.read_bytes()+b" ")
            self.check("SHA-256")
            file.unlink()
            self.check("缺少文件")
        self.fixture()
        shutil.rmtree(self.efi/"Kexts/FLMHKeyboard.kext")
        self.check("缺少文件")

    def test_order(self):
        self.fixture(3)
        self.rows.reverse()
        self.check("[FAIL] 原生加载顺序")
        self.fixture()
        self.rows.insert(0, bundle(self.efi, "Client.kext", "test.client", ["test.provider"]))
        self.rows.append(bundle(self.efi, "Provider.kext", "test.provider"))
        self.check("依赖缺失或顺序错误")
        self.rows.insert(0, self.rows.pop())
        self.check()

    def test_duplicates(self):
        self.fixture()
        self.rows.append(self.rows[0])
        self.check("重复 BundlePath")
        self.rows[-1] = bundle(self.efi, "Copy.kext", "org.hacktion.FLMHTouchpad")
        self.check("重复 BundleID")

    def test_bad_inputs(self):
        self.fixture()
        self.rows[0]["MinKernel"] = "25.7.0"
        self.check("目标系统无法加载")
        self.rows[0]["Enabled"] = 1
        self.check("不是布尔值")
        self.rows[0].update(Enabled=True, BundlePath="../Outside.kext")
        self.check("非法路径")
        (self.stage/"ACPI/SSDT-BAT0.aml").write_bytes(b"changed")
        self.check("审查包 SHA-256")


class Stage(unittest.TestCase):
    def test_dispatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root/"native-platform/scripts/stage_all_tiers.sh"
            script.parent.mkdir(parents=True)
            shutil.copy(BASE/"scripts"/script.name, script)
            for path in ("native-input/scripts/stage_usb_input.sh", "native-platform/flmh-trim/build.sh",
                         "native-kext/scripts/verify_abi_and_build.sh", "native-kext/scripts/stage_usb_package.sh",
                         "native-media/scripts/stage_usb_media.sh"):
                stub = root/path
                stub.parent.mkdir(parents=True, exist_ok=True)
                stub.write_text('echo "${0##*/} ${FLMH_STAGE_ALLOW_START-}:${XE_STAGE_ALLOW_START-}:${XE_METAL_LIVE-}"\n')
            (root/"native-platform/usb_manifest").mkdir()
            for n in (1, 2, 3):
                (root/f"native-platform/usb_manifest/stage_tier{n}_usb.py").write_text(f"print({n})")
            assembled = subprocess.run(["bash", script, "--assemble-only", "--tier", "all"],
                                       capture_output=True, text=True, check=True)
            self.assertEqual(assembled.stdout.splitlines(), ["1", "2", "3"])
            inputs = ["stage_usb_input.sh 0::", "stage_usb_input.sh 1::"]
            platform = ["build.sh 0::", "build.sh 1::"]
            graphics = ["verify_abi_and_build.sh ::0", "stage_usb_package.sh :0:",
                        "stage_usb_package.sh :1:", "stage_usb_media.sh ::"]
            for tier, expected in {"1": inputs+["1"], "2": inputs+platform+["2"],
                                   "3": inputs+platform+graphics+["3"],
                                   "all": inputs+["1"]+platform+["2"]+graphics+["3"], "4": []}.items():
                result = subprocess.run(["bash", script, "--tier", tier], capture_output=True, text=True,
                                        env={"PATH": "/usr/bin:/bin"})
                self.assertEqual(result.returncode, 2 if tier == "4" else 0, result.stderr)
                self.assertEqual(result.stdout.splitlines(), expected)
