import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "board/flmh-2024/display"))
import edid_color_audit as audit


EDO142 = bytes.fromhex("""
00ffffffffffff00148f42015a51314305240104b51e1478037461af503cba23
0b50540000000101010101010101010101010101010100000011000000000000
0000000000000000000000fd003078f6f664010a202020202020000000fc0045
444f3134320a202020202020000000fe0044503430312d5356330a2020200124
702079020020000c848a598e000000000000170021001db80bd007400b800700
f4ca50c403ba34820b0045541e5fee5f191c2378260009070703000000500000
220014ff2f0c883f0b71019b001f007f077f001700050081000be305f200e606
05016b660700000000000000000000000000000000000000000000000000b190
""")


class Panel(unittest.TestCase):
    def test_golden(self):
        e = audit.decode(EDO142)
        self.assertEqual(e["range_hz"], [48, 120])
        self.assertEqual(e["rgbw"], [n/1024 for n in (701, 323, 241, 744, 141, 46, 320, 337)])
        panel = e["displayid"]
        self.assertEqual(panel["pixels"], [2880, 1920])
        self.assertEqual(panel["size_mm"], [300, 200])
        self.assertEqual(panel["rgbw"], e["rgbw"])
        for source in (panel, e):
            self.assertEqual(source["gamma"], 2.2)
            self.assertEqual(source["bpc"], 10)
        self.assertEqual(panel["full_nits"], 455.5)
        self.assertEqual(panel["peak10_nits"], 507.5)
        self.assertEqual(e["bt2020"], dict(RGB=True, YCC=True, cYCC=True))
        self.assertTrue(e["hdr"]["type1"] and e["hdr"]["pq"])
        for key, value in zip(("desired_max", "desired_avg", "desired_min"), (507.62038, 455.51545, .003825)):
            self.assertAlmostEqual(e["hdr"][key], value, places=5)

    def test_bounds(self):
        for i in range(len(EDO142)):
            with self.assertRaises(ValueError):
                audit.decode(EDO142[:i])
        for prefix, length in (("21001d", 255), ("81000b", 10), ("21001d", 28)):
            raw = bytearray(EDO142)
            raw[raw.index(bytes.fromhex(prefix), 128)+2] = length
            raw[-2] = -sum(raw[129:-2]) % 256
            raw[-1] = -sum(raw[128:-1]) % 256
            with self.assertRaises(ValueError):
                audit.decode(raw)

    def test_offline_roundtrip(self):
        with tempfile.TemporaryDirectory(prefix="matebook14-native-edid-", dir="/tmp") as root:
            source, output = Path(root)/"panel.bin", Path(root)/"panel.icc"
            source.write_bytes(EDO142)
            cmd = [sys.executable, "-B", audit.__file__, "--edid", source]
            write = cmd+["--write-icc", output]
            generated = json.loads(subprocess.check_output(write))["generated"]
            self.assertLess(generated["max_matrix_error_vs_edid"], 1/65536)
            self.assertNotEqual(subprocess.run(write, capture_output=True).returncode, 0)
            read = json.loads(subprocess.check_output(cmd+["--icc", output]))
            self.assertEqual(read["profiles"][str(output)], generated)

    def test_matrix_trc(self):
        e = audit.decode(EDO142)
        raw = audit.make_icc(e)
        self.assertIn(e["sha256"].encode(), raw)
        p = audit.profile(raw, e)
        self.assertTrue(p["ndin"]["matches"])
        self.assertEqual(p["trc_gamma"], (563/256,)*3)
        for i, target in enumerate(audit.D50):
            self.assertAlmostEqual(sum(p[c+"XYZ"][i] for c in "rgb"), target, delta=.00003)
        for actual, expected in zip(p["rXYZ"], (.58151, .26698, -.00127)):
            self.assertAlmostEqual(actual, expected, places=5)
        self.assertIn(b"vcgt"+bytes(4)+struct.pack(">I", 1)+audit.fixed([1, 0, 1]*3), raw)
        self.assertLess(p["delta_e76"]["sRGB"]["white"], .01)
        with self.assertRaises(ValueError):
            audit.profile(raw[:-1], e)
        with self.assertRaises(ValueError):
            audit.make_icc(dict(e, gamma=None))

    def test_write_icc_output_guard(self):
        with tempfile.TemporaryDirectory(prefix="matebook14-native-edid-guard-", dir="/tmp") as tmp:
            root = Path(tmp) / "workspace"
            root.mkdir()
            edid_file = Path(tmp) / "panel.bin"
            edid_file.write_bytes(EDO142)
            blocked = (
                Path("/Library/ColorSync/Profiles/Displays/test.icc"),
                Path("/System/Library/test.icc"),
                Path.home() / "Library/ColorSync/Profiles/test.icc",
                root / "efi-backup-2026/test.icc",
                root / "Snapdragon-Hackintosh/test.icc",
                root / "hackintosh-matebook14-tahoe/test.icc",
                root / "intelxe-mtl/test.icc",
                root / "matebook14-native/test.icc",
            )
            for target in blocked:
                with self.subTest(target=str(target)):
                    with self.assertRaises(ValueError):
                        audit.guard_icc_output(target, root=root)
            allowed = Path(tmp) / "ok.icc"
            self.assertEqual(audit.guard_icc_output(allowed, root=root), allowed.resolve())
            res = subprocess.run(
                [sys.executable, "-B", audit.__file__, "--edid", str(edid_file),
                 "--write-icc", str(audit.MONOREPO_ROOT / "matebook14-native/bad.icc")],
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("refusing --write-icc output", res.stderr)
            res_gen = subprocess.run(
                [sys.executable, "-B", audit.__file__, "--edid", str(edid_file),
                 "--generate-icc", str(audit.MONOREPO_ROOT / "matebook14-native/bad.icc")],
                capture_output=True, text=True,
            )
            self.assertNotEqual(res_gen.returncode, 0)
            self.assertIn("refusing --generate-icc output", res_gen.stderr)

    def test_generate_icc_v4_and_v2_roundtrip(self):
        e = audit.decode(EDO142)
        self.assertEqual(e["monitor_name"], "EDO142")

        raw_v4 = audit.make_icc(e, version=4, trc="gamma22")
        self.assertEqual(len(raw_v4) % 4, 0)
        self.assertEqual(struct.unpack_from(">I", raw_v4, 8)[0], 0x04300000)
        self.assertEqual(raw_v4[36:40], b"acsp")
        self.assertIn(e["sha256"].encode("utf-16-be"), raw_v4)
        self.assertIn("EDO142 Native (EDID Gamma 2.2)".encode("utf-16-be"), raw_v4)

        p4 = audit.profile(raw_v4, e)
        self.assertEqual(p4["icc_version"], "4.3.0")
        self.assertTrue(p4["profile_id_valid"])
        self.assertEqual(len(p4["profile_id"]), 32)
        self.assertTrue(p4["device_match"])
        self.assertTrue(p4["ndin"]["matches"])
        self.assertEqual(p4["trc_type"], ["para", "para", "para"])
        for g in p4["trc_gamma"]:
            self.assertAlmostEqual(g, 2.2, delta=1e-5)
            self.assertEqual(round(g, 4), 2.2)
        self.assertLess(p4["max_matrix_error_vs_projection"], 1/65536)
        self.assertAlmostEqual(p4["max_matrix_error_vs_edid"], 83.29433113381 / 65536, places=14)

        # Verify chad Bradford adaptation maps panel native white point to PCS D50.
        self.assertIsNotNone(p4["chad"])
        wx, wy = e["rgbw"][6], e["rgbw"][7]
        native_white = [wx / wy, 1.0, (1.0 - wx - wy) / wy]
        chad_rows = [p4["chad"][i:i+3] for i in (0, 3, 6)]
        adapted = audit.mul(chad_rows, native_white)
        for actual, expected in zip(adapted, audit.D50):
            self.assertAlmostEqual(actual, expected, delta=1e-4)

        # Verify ICC v4 Profile ID checksum detects tampering.
        tampered = bytearray(raw_v4)
        tampered[84] ^= 0x01
        self.assertFalse(audit.profile(bytes(tampered), e)["profile_id_valid"])

        # Verify sRGB / Apple Display P3 smooth TRC in both v4 (para type 3) and v2 (1024-entry curv LUT).
        p4_srgb = audit.profile(audit.make_icc(e, version=4, trc="srgb"), e)
        self.assertEqual(p4_srgb["trc_type"], ["para", "para", "para"])
        for g in p4_srgb["trc_gamma"]:
            self.assertAlmostEqual(g, 2.4, delta=1e-4)
        self.assertLess(p4_srgb["max_matrix_error_vs_projection"], 1/65536)
        self.assertEqual(p4_srgb["max_matrix_error_vs_edid"], p4["max_matrix_error_vs_edid"])
        self.assertLess(p4_srgb["delta_e76"]["sRGB"]["white"], 0.01)

        p2_srgb = audit.profile(audit.make_icc(e, version=2, trc="srgb"), e)
        self.assertEqual(p2_srgb["icc_version"], "2.4.0")
        self.assertEqual(p2_srgb["trc_type"], ["curv", "curv", "curv"])
        self.assertEqual(p2_srgb["trc_gamma"], (None, None, None))
        self.assertLess(p2_srgb["max_matrix_error_vs_edid"], 1/65536)
        self.assertLess(p2_srgb["delta_e76"]["sRGB"]["white"], 0.01)

        # Verify CLI --generate-icc roundtrip and no-overwrite guard.
        with tempfile.TemporaryDirectory(prefix="matebook14-native-gen-icc-", dir="/tmp") as root:
            edid_bin = Path(root) / "panel.bin"
            icc_out = Path(root) / "sub" / "EDO142-Native.icc"
            edid_bin.write_bytes(EDO142)
            cmd = [sys.executable, "-B", audit.__file__, "--edid", str(edid_bin)]
            gen = json.loads(subprocess.check_output(cmd + ["--generate-icc", str(icc_out)]))
            self.assertEqual(gen["generated"], json.loads(json.dumps(p4)))
            self.assertTrue(icc_out.is_file())
            self.assertNotEqual(
                subprocess.run(cmd + ["--generate-icc", str(icc_out)], capture_output=True).returncode,
                0,
            )
            reloaded = json.loads(subprocess.check_output(cmd + ["--icc", str(icc_out)]))
            self.assertEqual(reloaded["profiles"][str(icc_out)], gen["generated"])

    def test_v43_xyz_nonnegative_nearest_d50_and_strict_readback(self):
        edid = audit.decode(EDO142)
        for trc in ("gamma22", "srgb", "edid", "curv"):
            raw = audit.make_icc(edid, version=4, trc=trc)
            parsed = audit.profile(raw, edid, strict_xyz=True)
            self.assertTrue(parsed["matches_pcs_fit"])
            self.assertLess(min(parsed["chad"]), 0)
            tags = {}
            for i in range(struct.unpack_from(">I", raw, 128)[0]):
                name, start, size = struct.unpack_from(">4sII", raw, 132 + 12*i)
                if raw[start:start+4] == b"XYZ ":
                    self.assertEqual(size, 20)
                    tags[name] = struct.unpack_from(">3i", raw, start+8)
                    self.assertGreaterEqual(min(tags[name]), 0)
                    if name == b"rXYZ":
                        red_z = start + 16
            self.assertEqual(tags, {b"rXYZ": (38110, 17496, 0), b"gXYZ": (16276, 45118, 2282),
                                    b"bXYZ": (8804, 2922, 51779), b"wtpt": (63190, 65536, 54061)})
            self.assertEqual(tuple(map(sum, zip(tags[b"rXYZ"], tags[b"gXYZ"], tags[b"bXYZ"]))),
                             struct.unpack_from(">3i", raw, 68))
            for value in (-83, 1):
                bad = bytearray(raw)
                struct.pack_into(">i", bad, red_z, value)
                with self.assertRaises(ValueError):
                    audit.profile(bytes(bad), edid, strict_xyz=True)
                self.assertFalse(audit.profile(bytes(bad), edid)["matches_pcs_fit"])

    def test_colorsync_verify_generated_profiles(self):
        import ctypes
        try:
            cs = ctypes.CDLL("/System/Library/Frameworks/ApplicationServices.framework/Frameworks/ColorSync.framework/ColorSync")
            cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        except OSError:
            self.skipTest("ColorSync framework unavailable")
        cf.CFDataCreate.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long]
        cf.CFDataCreate.restype = ctypes.c_void_p
        cf.CFRelease.argtypes = [ctypes.c_void_p]
        cs.ColorSyncProfileCreate.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        cs.ColorSyncProfileCreate.restype = ctypes.c_void_p
        cs.ColorSyncProfileVerify.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p)]
        cs.ColorSyncProfileVerify.restype = ctypes.c_bool

        e = audit.decode(EDO142)
        for version, trc in ((4, "gamma22"), (4, "srgb"), (2, "curv"), (2, "srgb")):
            with self.subTest(version=version, trc=trc):
                raw = audit.make_icc(e, version=version, trc=trc)
                data = cf.CFDataCreate(None, raw, len(raw))
                err = ctypes.c_void_p()
                prof = cs.ColorSyncProfileCreate(data, ctypes.byref(err))
                self.assertTrue(prof, f"ColorSyncProfileCreate failed for v{version}/{trc}")
                errs, warns = ctypes.c_void_p(), ctypes.c_void_p()
                ok = cs.ColorSyncProfileVerify(prof, ctypes.byref(errs), ctypes.byref(warns))
                self.assertTrue(ok)
                self.assertFalse(errs.value)
                self.assertFalse(warns.value)
                cf.CFRelease(prof)
                cf.CFRelease(data)

    def test_panel_snapshot_10bit_classification(self):
        true_10 = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 ddi=8a100006 bpc=10 lanes=4 msa=00000041 "
            "pipe_misc=01000000 dither=0 ten=1 plane10=1 bpc10_active=1 bpc10_optin=1 "
            "ctm_allowed=1 ctm_active=0 hdr_optin=1 hdr_ready=1 hdr_active=0"
        )
        self.assertEqual(true_10["output_mode"], "true_10bit_direct")
        self.assertTrue(true_10["true_10bit_direct"])
        self.assertFalse(true_10["pseudo_10bit_dithered"])
        self.assertEqual(true_10["bpc"], 10)
        self.assertFalse(true_10["dither"])
        self.assertTrue(true_10["plane10"])
        self.assertTrue(true_10["bpc10_active"])
        self.assertTrue(true_10["ctm_allowed"])
        self.assertTrue(true_10["hdr_ready"])
        self.assertEqual(true_10["bpc10_fields"]["bpc10_optin"], "1")

        # Without explicit bpc10_active key, bpc=10 dither=0 plane10=1 still classifies as true 10-bit.
        true_10_legacy = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 bpc=10 dither=0 ten=1 plane10=1"
        )
        self.assertEqual(true_10_legacy["output_mode"], "true_10bit_direct")
        self.assertTrue(true_10_legacy["true_10bit_direct"])
        self.assertIsNone(true_10_legacy["bpc10_active"])

        # Contradictory telemetry (bpc=10 dither=0 plane10=1 but bpc10_active=0) must not claim true 10-bit.
        mismatch = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 bpc=10 dither=0 ten=1 plane10=1 bpc10_active=0"
        )
        self.assertEqual(mismatch["output_mode"], "link_10bit_mismatch")
        self.assertFalse(mismatch["true_10bit_direct"])

        # 10-bit link with 8-bit plane.
        plane8 = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 bpc=10 dither=0 ten=1 plane10=0 bpc10_active=1"
        )
        self.assertEqual(plane8["output_mode"], "link_10bit_plane_8bit")
        self.assertFalse(plane8["true_10bit_direct"])

        # 10-bit link with dithering enabled.
        dither10 = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 bpc=10 dither=1 ten=1 plane10=1"
        )
        self.assertEqual(dither10["output_mode"], "link_10bit_dithered")
        self.assertFalse(dither10["true_10bit_direct"])

        # Pseudo 10-bit via 8-bit temporal/spatial dithering (live GOP baseline).
        pseudo = audit.parse_panel_snapshot(
            "internal=1 pipe=0 live=1 ddi=8a000006 bpc=8 lanes=4 dither=1 "
            "ten=1 plane10=0 ctm_allowed=1 hdr_ready=1"
        )
        self.assertEqual(pseudo["output_mode"], "pseudo_10bit_8bit_dithered")
        self.assertTrue(pseudo["pseudo_10bit_dithered"])
        self.assertFalse(pseudo["true_10bit_direct"])

        # Native 8-bit undithered.
        native8 = audit.parse_panel_snapshot("internal=1 pipe=0 live=1 bpc=8 dither=0 ten=0 plane10=0")
        self.assertEqual(native8["output_mode"], "native_8bit")
        self.assertFalse(native8["true_10bit_direct"])
        self.assertFalse(native8["pseudo_10bit_dithered"])

        # Inactive or non-internal panel.
        for snap in ("internal=0", "internal=1 pipe=0 live=0 bpc=0 dither=0"):
            res = audit.parse_panel_snapshot(snap)
            self.assertEqual(res["output_mode"], "inactive")
            self.assertFalse(res["true_10bit_direct"])

        with self.assertRaises(ValueError):
            audit.parse_panel_snapshot("")
        with self.assertRaises(ValueError):
            audit.parse_panel_snapshot("bpc=notanint")

        # Offline CLI integration with --panel-snapshot.
        with tempfile.TemporaryDirectory(prefix="matebook14-native-edid-snap-", dir="/tmp") as root:
            edid_bin = Path(root) / "panel.bin"
            edid_bin.write_bytes(EDO142)
            out = json.loads(subprocess.check_output([
                sys.executable, "-B", audit.__file__,
                "--edid", str(edid_bin),
                "--panel-snapshot", "internal=1 pipe=0 live=1 bpc=10 dither=0 ten=1 plane10=1 bpc10_active=1",
            ]))
            self.assertEqual(out["panel_link"]["output_mode"], "true_10bit_direct")
            self.assertTrue(out["panel_link"]["true_10bit_direct"])

    def test_summarize_color_alignment(self):
        e = audit.decode(EDO142)
        edid_prof = audit.profile(audit.make_icc(e, version=4, trc="gamma22"), e)
        edid_prof["panel_icc_exact_match"] = True
        matched = audit.summarize_color_alignment({
            "/Library/ColorSync/Profiles/Displays/Built-In Retina OLED Display-test.icc": edid_prof,
            "NSScreen": edid_prof,
        })
        self.assertTrue(matched["active_matches_edid"])
        self.assertFalse(matched["suspected_generic_p3_mismatch"])
        self.assertEqual(len(matched["available_edid_disk_profiles"]), 1)

        p3_edid = dict(e, rgbw=[0.68, 0.32, 0.265, 0.69, 0.15, 0.06, 0.3127, 0.329])
        p3_prof = audit.profile(audit.make_icc(p3_edid, version=4, trc="srgb"), e)
        p3_prof["panel_icc_exact_match"] = False
        mismatched = audit.summarize_color_alignment({
            "/Library/ColorSync/Profiles/Displays/Built-In Retina OLED Display-test.icc": edid_prof,
            "NSScreen": p3_prof,
        })
        self.assertFalse(mismatched["active_matches_edid"])
        self.assertTrue(mismatched["suspected_generic_p3_mismatch"])
        self.assertGreater(mismatched["active_max_matrix_error_vs_edid"], 0.05)


if __name__ == "__main__":
    unittest.main()
