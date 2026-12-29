# SPDX-License-Identifier: MIT
from graphlib import CycleError
import json
from pathlib import Path
import plistlib
import tempfile
import unittest
from unittest.mock import patch

from usb_manifest import stage_tier3_usb as stage
from usb_manifest.verify_stack_bundle import GRAPHICS_PROBES, GRAPHICS_TOOLS, MEDIA, manifest

tier1, tier2 = stage.tier1, stage.tier2


def seal(folder):
    rows = [tier1.digest(p)+"  "+str(p.relative_to(folder)) for p in sorted(folder.rglob("*"))
            if p.is_file() and p.name != "SHA256SUMS"]
    (folder/"SHA256SUMS").write_text("\n".join(rows)+"\n")


def fixture(folder, group, header):
    folder.mkdir(parents=True)
    (folder/"REVIEW.txt").write_text(header+"\n")
    if group == "kext":
        for name in (*stage.IMPORT_MAPS, *GRAPHICS_PROBES, *GRAPHICS_TOOLS):
            (folder/name).parent.mkdir(parents=True, exist_ok=True)
            (folder/name).write_text("fixture")
    if group == "media":
        for name in MEDIA:
            (folder/name).write_text("fixture")
    for item in stage.PACKAGES[group]:
        name = Path(item).stem
        contents = folder/item/"Contents"
        for path in (contents/"MacOS"/name, contents/"_CodeSignature/CodeResources"):
            path.parent.mkdir(parents=True)
            path.write_bytes(b"fixture")
        data = dict(CFBundleIdentifier="org.hacktion."+name, CFBundleExecutable=name,
                    CFBundlePackageType="KEXT" if item.endswith(".kext") else "BNDL", OSBundleLibraries={})
        (contents/"Info.plist").write_bytes(plistlib.dumps(data))
    seal(folder)


def tables(folder):
    folder.mkdir()
    hashes = {}
    for name in tier1.REQUIRED:
        path = folder/("SSDT-"+name+".aml")
        data = bytearray(b"SSDT"+bytes([36])+bytes(31))
        data[9] = -sum(data) % 256
        path.write_bytes(data)
        hashes[path.name] = tier1.digest(path)
    tier1.verify_aml(folder, hashes)
    return hashes, {}


class Stage(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.out = root/"out"
        self.out.mkdir()
        self.graphics = root/"graphics"
        self.media = root/"native-media-usb-stage/review.fixture"
        fixture(self.graphics, "kext", stage.HEADER)
        fixture(self.media, "media", "review")
        fixture(root/"input", "input", tier1.HEADER)
        fixture(root/"platform", "platform", tier2.HEADER)
        locate = stage.locate
        for obj, key, value in (
                (stage, "GRAPHICS", self.graphics), (stage, "locate", lambda group: locate(group, root)),
                (tier1, "INPUT", root/"input"), (tier2, "SOURCE", root/"platform"),
                (tier1, "compile_tables", tables), (tier1, "verify_inputs", lambda path:
                    dict.fromkeys(stage.PACKAGES["input"], dict(start=1))),
                (tier2, "verify_platform", lambda path: dict(start=1)),
                (stage, "verify_graphics", lambda path: None), (stage, "inspect", lambda *args: None)):
            mock = patch.object(obj, key, value)
            mock.start()
            self.addCleanup(mock.stop)

    def test_graphics_probes_and_diagnostics_are_required_and_hashed(self):
        manifest(self.graphics, "kext")
        for name in ("xe_m1_live_probe", "xe_metal_live_probe", "parse_tier3_diag.py",
                     "tier3_blackbox/README.md", "tier3_blackbox/collect_boot_diag.sh",
                     "tier3_blackbox/org.hacktion.tier3diag.plist"):
            path = self.graphics/name
            original = path.read_bytes()
            path.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
                manifest(self.graphics, "kext")
            path.unlink()
            with self.assertRaisesRegex(ValueError, "missing package files"):
                manifest(self.graphics, "kext")
            path.write_bytes(original)
        (self.graphics/"tier3_blackbox/extra.sh").write_bytes(b"extra")
        seal(self.graphics)
        with self.assertRaisesRegex(ValueError, "unexpected or unsafe file"):
            manifest(self.graphics, "kext")

    def test_media_factory_evidence_is_required_and_hashed(self):
        manifest(self.media, "media")
        for name in ("factory.txt", "contract.txt", "vecs.bin", "vecs.txt"):
            path = self.media/name
            original = path.read_bytes()
            path.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
                manifest(self.media, "media")
            path.unlink()
            with self.assertRaisesRegex(ValueError, "missing package files"):
                manifest(self.media, "media")
            path.write_bytes(original)

    def change(self, name, **updates):
        path = self.graphics/(name+".kext")/"Contents/Info.plist"
        data = plistlib.loads(path.read_bytes())
        data.update(updates)
        path.write_bytes(plistlib.dumps(data))
        seal(self.graphics)

    def test_assembly(self):
        stage.assemble(self.out)
        plan = json.loads((self.out/"TIER3_MANIFEST.json").read_text())
        self.assertEqual(len(plan["bundle_ids"]), 7)
        self.assertEqual({p.name for p in (self.out/"Evidence").iterdir()},
                         {*stage.IMPORT_MAPS, "Discovery.md", "discovery.txt"})
        self.assertEqual(len(plan["kernel_enable"]), 5)
        self.assertEqual(len(plan["acpi_enable"]), 4)
        self.assertFalse(plan["live_boot_verified"])
        self.assertIn(stage.WARNING, (self.out/"TIER3_OPENCORE_CHANGES.md").read_text().splitlines()[0])
        self.assertEqual({p.name for p in (self.out/"Bundles").iterdir()}, {"XeMTLDriver.bundle", "XeVADriver.bundle"})
        self.assertTrue((self.graphics/"XeGraphics.kext").exists())
        expected = (self.out/"SHA256SUMS").read_text()
        seal(self.out)
        self.assertEqual(expected, (self.out/"SHA256SUMS").read_text())

    def test_missing_graphics(self):
        self.graphics.rename(self.graphics.with_name("away"))
        with self.assertRaisesRegex(ValueError, "缺少"):
            stage.assemble(self.out)

    def test_missing_media(self):
        self.media.rename(self.media.with_name("away"))
        with self.assertRaisesRegex(ValueError, "review"):
            stage.assemble(self.out)

    def test_tampered(self):
        (self.media/"XeVADriver.bundle/Contents/MacOS/XeVADriver").write_bytes(b"bad")
        with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
            stage.assemble(self.out)

    def test_disabled(self):
        (self.graphics/"REVIEW.txt").write_text(stage.HEADER.replace("START=1", "START=0"))
        seal(self.graphics)
        with self.assertRaisesRegex(ValueError, "START=1"):
            stage.assemble(self.out)

    def test_cycle(self):
        self.change("XeFramebuffer", OSBundleLibraries={"org.hacktion.XeGraphics": "1"})
        self.change("XeGraphics", OSBundleLibraries={"org.hacktion.XeFramebuffer": "1"})
        with self.assertRaises(CycleError):
            stage.assemble(self.out)

    def test_duplicate(self):
        self.change("XeGraphics", CFBundleIdentifier="org.hacktion.XeFramebuffer")
        with self.assertRaisesRegex(ValueError, "duplicate BundleID"):
            stage.assemble(self.out)
