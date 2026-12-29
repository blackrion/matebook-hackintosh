# SPDX-License-Identifier: MIT
import hashlib
from pathlib import Path
import tempfile
import unittest

from acceptance.baseline import SCHEMA, validate
from acceptance.collect_baseline import battery, topology
from usb_manifest import boot_plan, oc_patch_plan as oc
from usb_manifest.verify_stack_bundle import GRAPHICS_PROBES, GRAPHICS_TOOLS, IMPORT_MAPS
from unittest.mock import patch


class Blueprint(unittest.TestCase):
    def test_staged_review(self):
        mock_rows = [dict(item=name+".kext", id=name, libraries={}) for name in oc.ORDER]
        with patch.object(oc, "packages", return_value=mock_rows), patch.object(oc, "SOURCE_ONLY", False), \
                patch.object(boot_plan, "SCRIPTS", {}):
            for module in (boot_plan, oc):
                plan = module.plan()
                self.assertFalse(plan["boot_allowed"])
                self.assertEqual(len(plan["tiers"]), 3)
                text = module.render(plan)
                for term in ("Tier 1", "i8042", "0x44", "Tier 2", "键盘背光", "Tier 3", "VideoToolbox"):
                    self.assertIn(term, text)

    def test_dependencies(self):
        a = dict(id="a", item="a.kext", libraries={"b": "1"})
        b = dict(id="b", item="b.kext", libraries={"com.apple.kpi.bsd": "1"})
        self.assertEqual(oc.topology([a, b]), [b, a])
        with self.assertRaisesRegex(ValueError, "cycle"):
            oc.topology([a, dict(b, libraries={"a": "1"})])
        with self.assertRaisesRegex(ValueError, "unresolved"):
            oc.topology([a])

    def test_duplicate(self):
        with self.assertRaisesRegex(ValueError, "duplicate BundleID"):
            oc.topology([dict(id="x", item="x.kext"), dict(id="x", item="x.bundle")])

    def test_missing_and_tampered(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)/"native-kext-usb-stage"
            root.mkdir()
            names = ["REVIEW.txt", *IMPORT_MAPS, *GRAPHICS_PROBES, *GRAPHICS_TOOLS]
            for item in oc.PACKAGES["kext"]:
                names.extend(item+"/Contents/"+part for part in
                             ("Info.plist", "MacOS/"+Path(item).stem, "_CodeSignature/CodeResources"))
            digest = hashlib.sha256(b"sample").hexdigest()
            (root/"SHA256SUMS").write_text("".join(digest+"  "+name+"\n" for name in names))
            for name in names:
                path = root/name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"sample")
            binary = root/"XeGraphics.kext/Contents/MacOS/XeGraphics"
            binary.unlink()
            with self.assertRaisesRegex(ValueError, "missing package"):
                oc.packages(Path(tmp))
            binary.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
                oc.packages(Path(tmp))


class Silent(unittest.TestCase):
    def test_tree(self):
        rows = topology("""+-o Root  <class IORegistryEntry, id 1>
  +-o pci  <class IOPCIDevice, id 2>
    +-o port  <class AppleUSB30XHCIPort, id 3>
        "UsbConnector" = 9
    +-o bridge  <class IOThunderboltController, id 4>""")
        self.assertEqual([r["path"] for r in rows], ["Root/pci", "Root/pci/port", "Root/pci/bridge"])
        self.assertEqual([r["connector"] for r in rows], [None, 9, None])
        validate(rows, SCHEMA["properties"]["topology"])
        with self.assertRaises(ValueError):
            validate([dict(rows[0], connector=True)], SCHEMA["properties"]["topology"])
        self.assertIsNone(topology(""))

    def test_health(self):
        sample = battery('"CycleCount" = 0\n"AppleRawMaxCapacity" = 4800\n"DesignCapacity" = 6000\n"IsCharging" = No')
        validate(sample, SCHEMA["properties"]["battery"])
        self.assertEqual((sample["cycles"], sample["charging"], sample["health_pct"]), (0, False, 80))
        self.assertIsNone(battery('"DesignCapacity" = 0')["health_pct"])
        self.assertIsNone(battery(""))
        with self.assertRaises(ValueError):
            validate(dict(sample, charging=1), SCHEMA["properties"]["battery"])

    def test_ranges(self):
        rule = SCHEMA["$defs"]["ranges"]
        validate([dict(minimum=44100, maximum=48000)], rule)
        for bad in (dict(minimum=32), dict(minimum=64, maximum=32), dict(minimum=True, maximum=64), dict(minimum=0, maximum=float("inf"))):
            with self.assertRaises(ValueError):
                validate([bad], rule)
