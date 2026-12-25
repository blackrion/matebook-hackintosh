"""Offline checks for wireless firmware verification, patches, and lock parity."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
INTEGRATIONS = ROOT / "drivers/integrations"
WIRELESS = INTEGRATIONS / "wireless"
LOCK_PATH = INTEGRATIONS / "dependencies.lock.json"
BATTERY_LOCK_PATH = INTEGRATIONS / "battery/lock.json"


class WirelessIntegration(unittest.TestCase):
    def test_check_py_firmware_hash(self):
        lock = json.loads(LOCK_PATH.read_text())
        fw_name, expected_sha = next(iter(lock["firmware"].items()))
        self.assertEqual(fw_name, "iwlwifi-ma-b0-hr-b0-83.ucode")
        self.assertEqual(len(expected_sha), 64)
        int(expected_sha, 16)

        with tempfile.TemporaryDirectory(prefix="matebook14-native-fw-") as tmp:
            tmp_dir = Path(tmp)
            # Wrong content for expected filename must fail
            bad = tmp_dir / fw_name
            bad.write_bytes(b"not-valid-firmware")
            res = subprocess.run(
                [sys.executable, "-B", str(WIRELESS / "check.py"), str(bad)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("API83 mismatch", res.stderr)

            # Unknown filename must fail
            unknown = tmp_dir / "unknown.ucode"
            unknown.write_bytes(b"")
            res_unk = subprocess.run(
                [sys.executable, "-B", str(WIRELESS / "check.py"), str(unknown)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res_unk.returncode, 0)
            self.assertIn("API83 mismatch", res_unk.stderr)

    def test_check_py_accepts_matching_digest(self):
        # Verify check.py succeeds when the file's SHA-256 matches the lock entry.
        payload = b"synthetic-api83-firmware-payload"
        digest = hashlib.sha256(payload).hexdigest()
        with tempfile.TemporaryDirectory(prefix="matebook14-native-fwok-") as tmp:
            root = Path(tmp)
            wireless_dir = root / "wireless"
            wireless_dir.mkdir()
            (wireless_dir / "check.py").write_text((WIRELESS / "check.py").read_text())
            (root / "dependencies.lock.json").write_text(
                json.dumps({"firmware": {"iwlwifi-ma-b0-hr-b0-83.ucode": digest}})
            )
            fw = root / "iwlwifi-ma-b0-hr-b0-83.ucode"
            fw.write_bytes(payload)
            res = subprocess.run(
                [sys.executable, "-B", str(wireless_dir / "check.py"), str(fw)],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertEqual(res.stdout.strip(), "API83 SHA256 OK")

    def test_wireless_patches_stat_and_invariants(self):
        api83 = WIRELESS / "api83.patch"
        upstream = WIRELESS / "laobamac-upstream.patch"
        for patch in (api83, upstream):
            self.assertTrue(patch.is_file(), patch)
            subprocess.run(
                ["git", "apply", "--stat", str(patch)],
                check=True,
                stdout=subprocess.DEVNULL,
            )

        api83_text = api83.read_text()
        self.assertTrue(api83_text.startswith("Upstream-Status:"))
        self.assertIn("iwlwifi-ma-b0-hr-b0-83.ucode", api83_text)
        self.assertIn("static_assert(kTidTableCount == 9", api83_text)
        # 256-frame temporary cap removed under AIRPORT_VTD with -ENOMEM backoff preserved
        self.assertIn("-#ifdef notyet", api83_text)
        self.assertIn("+#ifdef AIRPORT_VTD", api83_text)
        self.assertIn(
            "     int size = sc->sc_device_family >= IWX_DEVICE_FAMILY_AX210 ? IWX_MIN_256_BA_QUEUE_SIZE_GEN3 : IWX_DEFAULT_QUEUE_SIZE;",
            api83_text,
        )
        self.assertIn("+            err = (err == ENOMEM) ? -ENOMEM : -EIO;", api83_text)
        self.assertNotIn("+#ifdef notyet", api83_text)

        upstream_text = upstream.read_text()
        self.assertTrue(upstream_text.startswith("Upstream-Status: Backport"))
        # Key markers for laobamac/itlwm PR #36, #32, #34, #33
        for marker in (
            "suite[3] == 8 || suite[3] == 24",
            "ie[0] == 244",
            "ieee80211_vht_chandef_usable",
            "ieee80211_ht40_chandef_usable",
            "bus_dmamap_rx_data",
            "bus_dmamap_read_used",
            "iwx_rx_buf_used",
            "val != 0xffffffff",
            "uint32_t suspendTU;",
            "timing.suspendTU",
        ):
            with self.subTest(marker=marker):
                self.assertIn(marker, upstream_text)

    def test_lock_parity_with_battery_sdk(self):
        import importlib.util

        self.assertFalse(BATTERY_LOCK_PATH.exists(), "battery/lock.json must be consolidated into dependencies.lock.json")
        lock = json.loads(LOCK_PATH.read_text())
        spec = importlib.util.spec_from_file_location("battery_build_lock_check", INTEGRATIONS / "battery/build_battery.py")
        bat_mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bat_mod)
        bat = bat_mod.LOCK
        self.assertEqual(lock["Lilu"]["revision"], bat["providers"]["Lilu"]["version"])
        self.assertEqual(lock["VirtualSMC"]["revision"], bat["version"])
        self.assertEqual(lock["VirtualSMC"]["commit"], bat["commit"])
        self.assertEqual(lock["VirtualSMC"]["archive_sha256"], bat["archive_sha256"])
        self.assertEqual(
            hashlib.sha256((INTEGRATIONS / "battery/smcbatterymanager-native.patch").read_bytes()).hexdigest(),
            lock["SMCBatteryManager"]["patch_sha256"],
        )
        self.assertEqual(
            hashlib.sha256((INTEGRATIONS / "sleep-lab/s0ix-mtl-flmh.patch").read_bytes()).hexdigest(),
            lock["S0ix"]["patch_sha256"],
        )
        self.assertEqual(len(lock["Lilu"]["commit"]), 40)
        self.assertEqual(len(lock["Lilu"]["archive_sha256"]), 64)


if __name__ == "__main__":
    unittest.main()
