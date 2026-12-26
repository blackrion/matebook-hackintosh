"""USB evidence must distinguish PSR/DC rollback from a successful S0ix cycle."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "drivers/integrations/sleep-lab"))
import collect_evidence as collect

PANEL = ("live=1 suspended=0 pending=0 wake_reason=0 target=260 readback=260 valid=1 "
         "bpc10_optin=1 bpc10_active=1 hdr_optin=1 hdr_ready=1 hdr_active=0")
PSR = ("enabled=1 active=1 requested=2 psr2_active=1 vrr_on=0 timeouts=0 "
       "aux_failures=0 source_errors=0 cleanup=0")
DMC = "enabled=1 loaded=1 loads=2 dc_state_en=00000002 dc_requested=6 dc_failures=0"


class DisplayEvidence(unittest.TestCase):
    def snapshot(self, panel=PANEL, psr=PSR, dmc=DMC):
        return collect.display_power(panel, psr, dmc, "sleep ticks=1\nwake ticks=2\n")

    def test_sdr_and_vrr_exclusion(self):
        ok = self.snapshot()
        self.assertEqual(ok["issues"], [])
        self.assertEqual(ok["dmc"]["dc_state_en"], "00000002")
        self.assertIsNone(ok["first_frame_verified"])
        vrr = PSR.replace("vrr_on=0", "vrr_on=1")
        self.assertIn("vrr-psr-conflict", self.snapshot(psr=vrr)["issues"])
        self.assertIn("unsafe-dc", self.snapshot(psr=vrr)["issues"])
        self.assertFalse(self.snapshot(psr=vrr.replace("active=1", "active=0"),
                                       dmc=DMC.replace("00000002", "00000000"))["issues"])

    def test_missing_errors_and_rollback(self):
        self.assertIn("dc-unreadable", self.snapshot(dmc="dc_state_en=ffffffff")["issues"])
        self.assertIn("dmc-reload", self.snapshot(dmc=DMC.replace("loads=2", "loads=1"))["issues"])
        self.assertIn("psr-not-restored", self.snapshot(psr=PSR.replace("psr2_active=1", "psr2_active=0"))["issues"])
        self.assertIn("psr-errors", self.snapshot(psr=PSR.replace("cleanup=0", "cleanup=1"))["issues"])
        self.assertIn("backlight-readback", self.snapshot(panel=PANEL.replace("readback=260", "readback=0"))["issues"])
        self.assertIn("bpc10", self.snapshot(panel=PANEL.replace("bpc10_active=1", "bpc10_active=0"))["issues"])
        self.assertIn("panel-not-restored", self.snapshot(panel=PANEL.replace("pending=0", "pending=1"))["issues"])
        self.assertIn("dc-not-restored", self.snapshot(dmc=DMC.replace("00000002", "00000001"))["issues"])
        missing = collect.display_power("", "", "", "")
        self.assertIn("panel-missing", missing["issues"])
        self.assertIsNone(missing["sleep_diag"])

    def test_matrices_do_not_mix_boot_sessions_or_stages(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "matrix.json"
            args = "intelxefb_psr=2 intelxefb_dc=5"
            record = dict(cycle=1, boot_session="a", display_power=self.snapshot())
            collect.append_matrix(path, record, boot_args=args)
            old = path.read_bytes()
            for boot, new_args in (("b", args), ("a", args.replace("dc=5", "dc=6"))):
                with self.assertRaises(ValueError):
                    collect.append_matrix(path, dict(record, cycle=2, boot_session=boot), boot_args=new_args)
                self.assertEqual(path.read_bytes(), old)
            collect.append_matrix(path, dict(record, cycle=2), boot_args=args)
            self.assertEqual(len(json.loads(path.read_text())["cycles"]), 2)


if __name__ == "__main__":
    unittest.main()
