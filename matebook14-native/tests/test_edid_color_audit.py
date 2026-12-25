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


if __name__ == "__main__":
    unittest.main()
