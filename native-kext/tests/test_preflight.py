# SPDX-License-Identifier: MIT
from pathlib import Path
import plistlib
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import preflight_tier3_volume as pf


class Preflight(unittest.TestCase):
    def audit(self, free=100, build=pf.BUILD, unsigned=None, stale=False):
        def command(*args):
            if args[0] == "diskutil":
                if args[1:] == ("info", "-plist", "/"):
                    return plistlib.dumps(dict(APFSContainerReference="disk2"))
                self.assertEqual(args[1:], ("apfs", "list", "-plist"))
                return plistlib.dumps(dict(Containers=[
                    dict(ContainerReference="disk1", CapacityFree=1000),
                    dict(ContainerReference="disk2", CapacityFree=free)]))
            if args[0] == "codesign":
                self.assertEqual(args[1:3], ("--verify", "--strict"))
                if args[3].name == unsigned:
                    raise subprocess.CalledProcessError(1, args, stderr=b"unsigned")
                return b""
            if args[0] == sys.executable:
                self.assertEqual(args[-2:], ("1", "--read-only"))
                if stale:
                    raise subprocess.CalledProcessError(1, args, stderr=b"unresolved")
                return b"verified"
            return {"sw_vers": b"25G342", "uname": b"x86_64"}[args[0]]

        with patch.object(pf, "run", command), patch.object(pf, "version", return_value=build), \
                patch.object(pf, "aux_inputs", return_value={}), \
                patch.object(pf, "hashes", return_value={}), patch.object(pf, "discovery", return_value={}):
            return pf.audit(Path("/mock"), 80)

    def test_success_is_not_boot_approval(self):
        report = self.audit()
        self.assertTrue(report["offline_ok"])
        self.assertFalse(report["boot_ready"])

    def test_wrong_container_has_space(self):
        self.assertIn("apfs", self.audit(free=79)["errors"])

    def test_wrong_kdk(self):
        self.assertIn("kdk", self.audit(build="25G341")["errors"])

    def test_unsigned(self):
        for item in pf.BUNDLES:
            self.assertIn(item, self.audit(unsigned=item)["errors"])

    def test_unresolved(self):
        self.assertIn("start1_imports", self.audit(stale=True)["errors"])


if __name__ == "__main__":
    unittest.main()
