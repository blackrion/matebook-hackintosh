# SPDX-License-Identifier: MIT
"""Offline contract tests. Run with python3 -B -m unittest discover -s tests -p test_mtl_media_gate.py."""
import os
from pathlib import Path
import unittest
from unittest.mock import patch

import mtl_media_gate as gate


STATS = """video queues: multi-engine 20, single-engine 0 (vcs_single 0); user interrupts VCS0 100 VCS1 0 VCS2 1 VCS3 0
recovery (rb8d): CAT errors 0, GuC context resets of a primary engine 0; GT resets for a job stuck after one 0 (taken off instead 0), for a job never started in 5000 ms 0
jobs: direct 500, via worker 100, now waiting 0 in 0 queues; worker runs 4; bans 2 (watchdog 1); same-queue in-fences skipped 42
TDR: checks 20, re-enabled 5, never started 0; GuC context resets 2; GT resets 1 (queues banned 0, replayed 0); H2G full 0, dead 0; page faults 0 (lost 0)
"""
DECODER = """metal: Intel Arc Graphics
session (hvc1, hardware required) -> 0, using hardware yes
METADATA primaries=9 transfer=16 matrix=9 sar=1/1 mdcv=- clli=-
 frame 1 pts 512 1920x1080 fmt x420 Y[0]=0 md5 bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
 frame 2 pts 0 1920x1080 fmt x420 Y[0]=0 md5 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
LIFETIME open_ms 80.130 close_ms 2.800
DECODER HEVC 1920x1080 path=direct frames=2 errors=0 fps=50.0
RESULT frames 2 errors 0 samples 2 wall_ms 40.0 ms_per_frame 20.0 cpu_pct 52
"""
REF = """#hash: MD5
0, 0, 0, 1, 6220800, aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
0, 1, 1, 1, 6220800, bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
"""
HEADER = """Metal: 1 device(s) (27 ms): [Intel Arc Graphics]
vtencq: H.264 1920x1080 8-bit, 120 frames per pattern at 30 fps, VBR 8000 kbit/s, reordering, decoder sw
encoder: io.github.yusufklncc.intelxe.videoencoder.h264 (hardware yes)
"""
ENCODE = HEADER + "".join(
    f"{p} 120/120 1 4000 -50.0% 300.0 42.00 48.0 48.0 43.00 37.0 sw 0 0 {src}\n"
    for p, src in zip(gate.PATTERNS, gate.SOURCE[8])
) + "all 480/480 4 4000 -50.0% 300.0 42.00 48.0 48.0 43.00 37.0 0 0\nRESULT: ok\n"


def upload_text():
    text = HEADER
    for mode in gate.MODES:
        method, depth = mode.split(":")
        imported = 120 if method == "import" else 0
        text += (f"  {mode} stream 0123456789abcdef | H.264 1920x1080 upload={method} async={depth} "
                 f"frames=120 out=120 bytes=2000000 errors=0 fps=300.0 imported={imported} fallback=0\n"
                 f"  {mode} process_cpu_ms_per_frame=1.235\n"
                 f"{mode} 120/120 1 4000 -50.0% 299.0 (not decoded) 0\n")
    return text + "UPLOAD: bit-identical streams in every mode\nRESULT: ok\n"


class TelemetryTests(unittest.TestCase):
    def test_cumulative_baseline(self):
        before = gate.snapshot(STATS)
        after = gate.snapshot(STATS.replace("checks 20", "checks 31").replace("VCS2 1", "VCS2 8"))
        gate.check_counters(before, after)
        self.assertEqual(after["vcs"] - before["vcs"], 7)

    def test_watchdog_ban_without_gt_reset_still_stops_run(self):
        before = gate.snapshot(STATS)
        for change in ("bans 3 (watchdog 2)", "bans 3 (watchdog 1)", "bans 2 (watchdog 0)"):
            after = gate.snapshot(STATS.replace("bans 2 (watchdog 1)", change))
            with self.subTest(change=change), self.assertRaises(gate.ResetError):
                gate.check_counters(before, after)

    def test_missing_reset_data_is_never_zero(self):
        for field in ("TDR:", "VCS", "GT resets 1", "recovery", "CAT errors", "page faults", "jobs:", "watchdog"):
            with self.subTest(field=field), self.assertRaises(gate.EvidenceError):
                gate.snapshot(STATS.replace(field, "unknown"))

    def test_any_new_reset_fault_or_counter_restart_stops_run(self):
        before = gate.snapshot(STATS)
        for name in before:
            with self.subTest(name=name), self.assertRaises(gate.ResetError):
                gate.check_counters(before, {**before, name: before[name] + (-1 if name == "vcs" else 1)})
        with self.assertRaises(gate.ResetError):
            gate.check_counters(before, {**before, "gt": 0})


class DecodeTests(unittest.TestCase):
    def test_decode_order_and_timing(self):
        self.assertEqual(gate.match_frames(DECODER, REF, "1920x1080", "x420", 2), 2)
        result = gate.parse_decode(DECODER, "hevc", "1920x1080", 2)
        self.assertEqual((result["fps"], result["open_ms"], result["close_ms"]), (50.0, 80.13, 2.8))
        for broken in (DECODER.replace("close_ms 2.800", "close_ms 20123.000"),
                       DECODER.replace("LIFETIME", "OLD")):
            with self.assertRaises(gate.EvidenceError):
                gate.parse_decode(broken, "hevc", "1920x1080", 2)
        self.assertEqual(gate.read_metadata(DECODER)["cicp"], "9/16/9")

    def test_no_subset_or_multiset_match(self):
        for before, after in (("512", "0"), ("pts 0", "pts -1"), ("frame 2", "frame 1"),
                              ("x420", "xf20"), ("aaaa", "cccc"), ("1920x1080", "1280x720")):
            with self.subTest(before=before), self.assertRaises(gate.EvidenceError):
                gate.match_frames(DECODER.replace(before, after), REF, "1920x1080", "x420", 2)
        for sw in ("", REF.splitlines()[1], REF.replace("6220800", "3110400"), REF.replace("1, 1, 1", "1, 0, 1")):
            with self.subTest(sw=sw), self.assertRaises(gate.EvidenceError):
                gate.match_frames(DECODER, sw, "1920x1080", "x420", 2)

    def test_real_activation_and_complete_timing_required(self):
        for old, new in (("hardware yes", "hardware no"), ("DECODER", "OTHER"), ("frames=2", "frames=0"),
                         ("errors 0", "errors 1"), ("samples 2", "samples 1"), ("40.0", "0.0")):
            with self.subTest(old=old), self.assertRaises(gate.EvidenceError):
                gate.parse_decode(DECODER.replace(old, new), "hevc", "1920x1080", 2)

    def test_reference_layout_and_full_range(self):
        for stream in gate.DECODES:
            codec, fmt, _, generate, ref = gate.clip_args(stream, "3840x2160", 60)
            self.assertIn(codec, gate.FOURCC)
            self.assertIn("3840x2160", " ".join(generate))
            self.assertIn("p010le" if fmt == "x420" else "nv12", ref)
        for color, (stream, fmt, *_) in gate.COLORS.items():
            *_, ref = gate.clip_args(stream, "640x360", 10, color)
            self.assertEqual("scale=in_range=pc:out_range=pc" in ref, fmt in ("xf20", "420f"))


class EncodeTests(unittest.TestCase):
    def test_reference_matches_readme(self):
        readme = (gate.HERE.parent / "README.md").read_text().split("**Reference: Apple's hardware encoders**")[1]
        for case, (y, avg, rate) in gate.M1.items():
            variant, mode = case.split("-")
            name = {"h264": "H.264", "hevc": "HEVC", "hevc10": "HEVC Main10"}[variant]
            row = next(line for line in readme.splitlines() if line.startswith(f"| {name} {mode.upper()} 8 Mbit/s |"))
            self.assertTrue(row.endswith(f"| {y:.2f}, {avg:.2f} | {rate:+.1f}% |"))

    def test_apples_reference_is_matched_by_configuration(self):
        row = gate.parse_encode(ENCODE, 0, "h264-vbr", False)
        self.assertEqual((row["m1_y"], row["delta_y"], row["m1_rate_pct"]), (41.22, 0.78, -29.0))
        self.assertIsNone(gate.rate_gap(row, False))
        self.assertTrue(gate.rate_gap({**row, "case": "h264-cbr"}, False))
        self.assertTrue(gate.rate_gap({**row, "rate_pct": 423.4}, False))
        self.assertIsNone(gate.rate_gap({**row, "rate_pct": 423.4}, True))

    def test_refuse_false_success(self):
        for old, new in (("hardware yes", "hardware no"), ("120/120", "119/120"), ("sw 0 0", "sw 0 1"),
                         ("sw 0 0", "hw 0 0"), ("42.00", "nan"), ("42.00", "10.0"), ("-50.0%", "+20.0%"),
                         ("8-bit", "10-bit"), (gate.SOURCE[8][0], "ffffffffffffffff"), ("noise", "gradient")):
            with self.subTest(old=old), self.assertRaises(gate.EvidenceError):
                gate.parse_encode(ENCODE.replace(old, new), 0, "h264-vbr", False)

    def test_rejected_rate_never_promoted_to_vbr(self):
        rejected = "".join(f"RATE rejected pattern={p} property=AverageBitRate status=-12900\n"
                           for p in gate.PATTERNS)
        text = ENCODE.replace("RESULT: ok", rejected + "RESULT: frames ok, rate rejected")
        row = gate.parse_encode(text, 3, "h264-vbr", False)
        self.assertNotIn("delta_y", row)
        self.assertIn("-12900", gate.rate_gap(row, False))
        with self.assertRaises(gate.EvidenceError):
            gate.parse_encode(text.replace("-12900", "-12915"), 3, "h264-vbr", False)
        with self.assertRaises(gate.EvidenceError):
            gate.parse_encode(text, 0, "h264-vbr", False)

    def test_upload_checks_observed_modes_and_hashes(self):
        text = upload_text()
        row = gate.parse_upload(text, 0, "h264", 120)
        self.assertEqual(row["modes"]["import:4"]["cpu_ms"], 1.235)
        for old, new in (("0123456789abcdef", "0123456789abcdee"), ("fallback=0", "fallback=1"),
                         ("imported=120", "imported=0"), ("async=4", "async=2"), ("upload=import", "upload=copy"),
                         ("process_cpu_ms_per_frame", "upload_ms"), ("bit-identical streams", "streams DIFFER")):
            with self.subTest(old=old), self.assertRaises(gate.EvidenceError):
                gate.parse_upload(text.replace(old, new, 1), 0, "h264", 120)


class GateTests(unittest.TestCase):
    def test_inherited_overrides_cannot_disable_hardware_requirement(self):
        with patch.dict(os.environ, VTDEC_NOSPEC="1", INTELXEDEC_DIRECT="0", INTELXEVENC_UPLOAD="copy",
                        INTELXEDEC_TRACE="/invalid", NVMTL_NO_INTELXEDEC="1"):
            run = gate.Gate(Path("/tmp/xe-wave2-track-d/example"), "ffmpeg", False)
            self.assertEqual(run.env["NVMTL_PROCESS_ENV"], "1")
            self.assertFalse(any(k.startswith(("INTELXE", "VTDEC_", "NVMTL_NO_INTELXE")) for k in run.env))

    def test_missing_device_is_not_a_pass(self):
        run = gate.Gate(Path("."), "ffmpeg", False)
        with patch.object(run, "prepare", side_effect=gate.EvidenceError("missing TDR")):
            self.assertEqual(run.execute(), 2)
        self.assertIn("missing TDR", gate.markdown(run.report))

    def test_reset_aborts_remaining_work(self):
        run = gate.Gate(Path("."), "ffmpeg", False)
        with patch.object(run, "prepare"), patch.object(run, "encode") as enc, \
             patch.object(run, "counters", side_effect=gate.ResetError("new reset")), \
             patch.object(run, "decode") as dec, patch("sys.stderr"):
            self.assertEqual(run.execute(), 1)
            enc.assert_called_once()
            dec.assert_not_called()
        self.assertIn("new reset", run.report["errors"])

    def test_unsupported_does_not_hide_another_failure(self):
        run = gate.Gate(Path("."), "ffmpeg", True)
        with patch.object(run, "counters"), patch("sys.stderr"):
            with patch.object(run, "run", side_effect=gate.Unsupported("session -12906")):
                run.measure("unsupported", run.encode, "av1-vbr")
            with patch.object(run, "run", side_effect=gate.EvidenceError("bad MD5")):
                run.measure("broken", run.decode, "h264", "1920x1080")
        self.assertIn("-12906", run.report["gaps"][0])
        self.assertIn("bad MD5", run.report["errors"][0])

    def test_actual_av1_upload_mismatch_keeps_all_four_measurements(self):
        text = upload_text().replace("0123456789abcdef", "0123456789abcdee", 1)
        text = text.replace("bit-identical streams in every mode", "streams DIFFER between modes")
        text = text.replace("videoencoder.h264", "videoencoder.av1").replace("H.264", "AV1")
        run = gate.Gate(Path("."), "ffmpeg", False)
        with patch.object(run, "run", return_value=(text, 0)), self.assertRaises(gate.EvidenceError):
            run.upload("av1")
        row = run.report["upload"][0]
        self.assertFalse(row["identical"])
        self.assertEqual(len(row["modes"]), 4)

    def test_software_av1_decode_must_finish_without_parser_errors(self):
        self.assertEqual(gate.av1_software_check(REF, 2), 2)
        for text in (REF.splitlines()[1], REF + "[NULL] Failed to parse temporal unit.\n"):
            with self.assertRaises(gate.EvidenceError):
                gate.av1_software_check(text, 2)

    def test_hardware_error_diagnostics_keep_counts_and_codes(self):
        text = ("RATE rejected pattern=scroll property=AverageBitRate status=-12900\n"
                "  encode error -12912\ncopy:2 118/120 1 ...\nUPLOAD: streams DIFFER between modes\n")
        msg = gate.command_failure("uma-av1", 1, text)
        for detail in ("-12900", "-12912", "118/120", "stream hashes differ", "uma-av1.log"):
            self.assertIn(detail, msg)

    def test_quick_run_cannot_claim_an_apple_delta(self):
        text = HEADER.replace("120 frames", "30 frames") + (
            "scroll 30/30 1 4000 -50.0% 300.0 42.0 48.0 48.0 43.0 37.0 sw 0 0 0123456789abcdef\n"
            "all 30/30 1 4000 -50.0% 300.0 42.0 48.0 48.0 43.0 37.0 0 0\nRESULT: ok\n")
        row = gate.parse_encode(text, 0, "h264-vbr", True)
        self.assertNotIn("delta_y", row)
        self.assertNotIn("m1_y", row)
        with self.assertRaises(gate.EvidenceError):
            gate.parse_encode(text, 0, "h264-vbr", False)


if __name__ == "__main__":
    unittest.main()
