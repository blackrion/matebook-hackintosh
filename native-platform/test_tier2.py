# SPDX-License-Identifier: MIT
from pathlib import Path
import tempfile
import unittest

from usb_manifest import stage_tier2_usb as tier


class TierTwo(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.source = Path(work.name)/"source"
        self.copy = Path(work.name)/"copy"

    def fixture(self, header=tier.HEADER):
        self.source.mkdir()
        (self.source/"REVIEW.txt").write_text(header+"\n")
        for item in ("Info.plist", "MacOS/FLMHPlatformNative", "_CodeSignature/CodeResources"):
            path = self.source/tier.BUNDLE/"Contents"/item
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")
        rows = [tier.tier1.digest(p)+"  "+str(p.relative_to(self.source)) for p in sorted(self.source.rglob("*"))
                if p.is_file()]
        (self.source/"SHA256SUMS").write_text("\n".join(rows)+"\n")

    def test_missing(self):
        with self.assertRaisesRegex(ValueError, "FLMH_STAGE_ALLOW_START=1"):
            tier.copy_platform(self.source, self.copy)

    def test_tamper(self):
        self.fixture()
        (self.source/tier.BUNDLE/"Contents/MacOS/FLMHPlatformNative").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
            tier.copy_platform(self.source, self.copy)
        self.assertFalse(self.copy.exists())

    def test_disabled(self):
        self.fixture(tier.HEADER.replace("START=1", "START=0"))
        with self.assertRaisesRegex(ValueError, "START=1"):
            tier.copy_platform(self.source, self.copy)

    def test_copy(self):
        self.fixture()
        expected = tier.copy_platform(self.source, self.copy)
        self.assertEqual(tier.manifest(self.copy, "platform"), expected)
        self.assertEqual(tier.manifest(self.source, "platform"), expected)
