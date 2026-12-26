# SPDX-License-Identifier: MIT
"""Source-build evidence checks. No GPU, SDK or FFmpeg required."""
from pathlib import Path
import unittest

import mtl_media_gate as gate


class StackTests(unittest.TestCase):
    def test_dyld_must_resolve_both_dependencies_locally_and_anv_from_system(self):
        stack = Path("/private/tmp/example")
        paths = [stack / (name + ".dylib") for name in ("libintelxevenc", "libavcodec.63", "libavutil.61")]
        paths.append(gate.INSTALLED / "libvulkan_intel.dylib")
        images = [f"dyld[1234]: <UUID> {path}\n" for path in paths]
        text = "".join(images)
        gate.check_images(text, stack, "libintelxevenc")
        for line in images:
            with self.subTest(line=line), self.assertRaises(gate.EvidenceError):
                gate.check_images(text.replace(line, ""), stack, "libintelxevenc")
        stale = images[1].replace(str(stack), str(gate.INSTALLED))
        for bad in (text + stale, text.replace(images[1], stale)):
            with self.assertRaises(gate.EvidenceError):
                gate.check_images(bad, stack, "libintelxevenc")

    def test_explicit_registration_does_not_load_metal(self):
        stack = Path("/private/tmp/example")
        for codec in ("h264", "hevc", "hevc10", "av1"):
            args = gate.encode_args(codec, False, 120, stack)
            self.assertNotIn("--metal", args)
            self.assertEqual(args[:2], ["--lib", stack / "libintelxevenc.dylib"])
            self.assertEqual("--declib" in args, codec == "av1")
            self.assertIn("--metal", gate.encode_args(codec, False, 120))

    def test_metadata_must_be_present_and_constant_on_every_fixture_frame(self):
        line = f"METADATA primaries=9 transfer=16 matrix=9 sar=4/3 mdcv={gate.HDR} clli=03e80190\n"
        self.assertEqual(gate.read_metadata(line * 10, 10)["cicp"], "9/16/9")
        for bad in (line * 9, line * 9 + line.replace("03e80190", "-"), line * 11):
            with self.assertRaises(gate.EvidenceError):
                gate.read_metadata(bad, 10)

    def test_hdr10_keyframe_sei_and_vui(self):
        stream = dict(profile="Main 10", pix_fmt="yuv420p10le", color_primaries="bt2020",
                      color_transfer="smpte2084", color_space="bt2020nc", sample_aspect_ratio="4:3")
        probe = dict(streams=[stream])
        sc = bytes.fromhex("00000001")
        sei = sc + bytes.fromhex("4e01891833c286c41d4c0bb884d03e803d134042009896800000030032900403e8019080")
        idr, other = sc + bytes.fromhex("260181"), sc + bytes.fromhex("020181")
        sequence = sei + idr + other
        self.assertEqual(gate.check_hdr10_stream(probe, 2 * sequence, 2), 2)
        for bad in (sequence, sequence + idr, sequence + sei + other + idr, sequence + sei + sequence,
                    sequence + sei[:-2] + b"\x00\x80" + idr):
            with self.assertRaises(gate.EvidenceError):
                gate.check_hdr10_stream(probe, bad, 2)
        for key in stream:
            with self.subTest(key=key), self.assertRaises(gate.EvidenceError):
                gate.check_hdr10_stream(dict(streams=[{**stream, key: "unknown"}]), sequence, 1)


if __name__ == "__main__":
    unittest.main()
