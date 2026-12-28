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
            if args[0] == "ioreg":
                return plistlib.dumps([])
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
        caps = report["capabilities"]
        self.assertEqual(caps["max_resources"], 32)
        self.assertEqual(caps["tile4_slots"], 3)
        self.assertEqual(len(caps["offline_profiles"]), 3)
        self.assertTrue(caps["program_requires_immutable_state"])
        self.assertEqual(caps["inline_profile_max_dwords"], 384)
        self.assertTrue(caps["reflected_direct_batches"])
        self.assertIn("lookupSurface", caps["iosurface_lookup"])
        self.assertFalse(caps["general_draw_dispatch"])
        self.assertFalse(caps["physical_handoff_verified"])
        self.assertEqual(report["contexts"], dict(observed=False, ready=False))

    def test_contexts(self):
        d = dict(step=9, failure=0, context_capacity=6, contexts_active=3,
                 compositor_guc_id=4, contexts_quarantined=0, contexts_banned=1,
                 contexts_restored=3, contexts_refused=0, context_submissions=12,
                 context_doorbells=21, context_timeouts=1)
        def status(**changes):
            data = plistlib.dumps([dict(XeGraphicsDiag=dict(d, **changes))])
            with patch.object(pf, "run", return_value=data):
                return pf.context_status()["ready"]
        self.assertTrue(status())
        self.assertFalse(status(step=10))
        self.assertFalse(status(contexts_active=1))
        self.assertFalse(status(contexts_quarantined=1))
        self.assertFalse(status(compositor_guc_id=0))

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
