# SPDX-License-Identifier: MIT
from pathlib import Path
import tempfile
import unittest

from usb_manifest import stage_tier1_usb as tier


class TierOne(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.inputs = self.root/"inputs"
        self.copy = self.root/"copy"

    def fixture(self, header=tier.HEADER):
        self.inputs.mkdir()
        (self.inputs/"REVIEW.txt").write_text(header+"\n")
        for item in tier.PACKAGES["input"]:
            for name in ("Info.plist", "MacOS/"+Path(item).stem, "_CodeSignature/CodeResources"):
                path = self.inputs/item/"Contents"/name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"fixture")
        rows = [tier.digest(p)+"  "+str(p.relative_to(self.inputs)) for p in sorted(self.inputs.rglob("*"))
                if p.is_file()]
        (self.inputs/"SHA256SUMS").write_text("\n".join(rows)+"\n")

    def test_missing_input(self):
        with self.assertRaisesRegex(ValueError, "FLMH_STAGE_ALLOW_START=1"):
            tier.copy_inputs(self.inputs, self.copy)

    def test_tampered_input(self):
        self.fixture()
        (self.inputs/"FLMHKeyboard.kext/Contents/MacOS/FLMHKeyboard").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
            tier.copy_inputs(self.inputs, self.copy)
        self.assertFalse(self.copy.exists())

    def test_disabled_input(self):
        self.fixture(tier.HEADER.replace("START=1", "START=0"))
        with self.assertRaisesRegex(ValueError, "START=1"):
            tier.copy_inputs(self.inputs, self.copy)

    def test_aml_inventory_and_integrity(self):
        data = bytearray(b"SSDT"+(36).to_bytes(4, "little")+bytes(28))
        data[9] = -sum(data) % 256
        hashes = {}
        for name in tier.REQUIRED:
            path = self.root/("SSDT-"+name+".aml")
            path.write_bytes(data)
            hashes[path.name] = tier.digest(path)
        tier.verify_aml(self.root, hashes)
        path.write_bytes(data+b"x")
        with self.assertRaisesRegex(ValueError, "AML SHA256"):
            tier.verify_aml(self.root, hashes)
        path.unlink()
        with self.assertRaisesRegex(ValueError, "missing"):
            tier.verify_aml(self.root, hashes)
