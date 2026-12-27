import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[1]/"tools/perf-suite"
sys.path.insert(0, str(HERE))
import frame_timeline as trace
import native_mac_gate as gate


def sample(i=0):
    return dict(round=0, index=i, origin=10, target=10, wake=10.001,
                acquire=10.002, acquired=10.004, commit=10.006, committed=10.007,
                completed=True, gpu_start=10.0065, gpu_end=10.009)


def recording():
    return dict(frames=[[0, 0, 10, 10.020]], submitted=1,
                timeline=[sample()], clock="CACurrentMediaTime")


class Timeline(unittest.TestCase):
    def test_scene_requires_real_motion_and_visible_window(self):
        recorded = dict(scene="material", seconds=13.5, distance_pt=4300, reduce_transparency=False,
                        visibility=dict(checks=2, awake_unlocked=2, draws=1200, visible=1200, maximum_hz=120))
        trace.validate_scene("material", recorded)
        timed = dict(recorded, start_s=1, end_s=14.5)
        foreground = dict(clock="CACurrentMediaTime", frames=[[0,0,1.5,1.51],[5,239,12,14.4]])
        trace.validate_scene("material", timed, foreground)
        for a, b in ((1.6,15.1), (.8,14.3)):
            with self.assertRaises(ValueError):
                trace.validate_scene("material", dict(timed, start_s=a, end_s=b), foreground)
        for change in (dict(seconds=1), dict(distance_pt=0), dict(reduce_transparency=True),
                       dict(visibility=dict(recorded["visibility"], visible=0)), dict(scene="plain")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                trace.validate_scene("material", dict(recorded, **change))

    def test_driver_ring(self):
        data = recording()
        data["pid"] = 12
        data["timeline"][0]["iosurface_id"] = 8
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"driver.bin"
            def replay(events, pid=12):
                ring = [trace.EVENT.pack(1, len(events), pid, 0, 0, 0, 0, 0)]
                for serial, kind, sid, ns in events:
                    ring.append(trace.EVENT.pack(serial, ns, 77, kind, sid, 19, 2, 0))
                path.write_bytes(b"".join(ring))
                report = trace.replay(data)
                trace.join_driver(report, path, data["pid"])
                return report

            # The last callback wraps onto slot zero. Two older events are lost.
            events = [(4, 12, 8, 10020100000), (5, 11, 8, 10009400000),
                      (3, 1, 0, 10006100000)]
            result = replay(events)
            self.assertEqual(result["driver"]["lost"], 2)
            frame = result["frames"][0]
            self.assertEqual(frame["cb_id"], 77)
            self.assertEqual(frame["marks"][0]["ready_retry_count"], 2)
            self.assertEqual(frame["marks"][0]["mark_token"], 19)
            self.assertAlmostEqual(frame["driver_us"]["commit_to_commit_enter"], 100)
            self.assertAlmostEqual(frame["driver_us"]["presented_to_drawable_presented_cb"], 100)
            with self.assertRaises(ValueError):
                replay(events, 13)
            for change in [(4, 12, 9, 10020100000), (4, 1, 0, 10006200000)]:
                self.assertEqual(replay([change, *events[1:]])["driver"]["joined"], 0)
            path.write_bytes(b"bad")
            with self.assertRaises(ValueError):
                trace.join_driver(trace.replay(data), path, 12)

    def test_signed_callback_and_surface_offsets(self):
        data = recording()
        data["timeline"][0].update(iosurface_id=8, presented_callback=10.021)
        row = sample(1)
        for key in (*trace.CPU, "gpu_start", "gpu_end"):
            row[key] += .01
        row["iosurface_id"] = 8
        data["timeline"].append(row)
        data["frames"].append([0,1,10,10.031])
        data["submitted"] = 2
        result = trace.replay(data)
        a, b = result["frames"]
        self.assertAlmostEqual(a["stages_ms"]["presented_to_callback"], 1)
        self.assertAlmostEqual(b["stages_ms"]["surface_presented_to_acquired"], -6)
        self.assertAlmostEqual(b["stages_ms"]["surface_callback_to_acquired"], -7)
        self.assertNotIn("presented_to_callback", b["stages_ms"])
        result["context"] = dict(frame_join=False, kernel={}, xctrace={})
        self.assertEqual(trace.summary(result)["timing_ms"]["surface_callback_to_acquired"]["negative_count"], 1)
        data["timeline"][0]["presented_callback"] = 8
        a, b = trace.replay(data)["frames"]
        self.assertIn("invalid_presentation_callback", a["issues"])
        self.assertNotIn("surface_callback_to_acquired", b["stages_ms"])

    def test_surface_reacquisition(self):
        data = dict(clock="CACurrentMediaTime", frames=[], timeline=[], submitted=6,
                    maximum_drawable_count=3, display_sync_enabled=False)
        for r, i, surface in [(0, 0, 7), (0, 1, 8), (0, 2, 7), (0, 3, 0), (0, 4, 7), (1, 0, 7)]:
            row = sample(i)
            for field in (*trace.CPU, "gpu_start", "gpu_end"):
                row[field] += i*.01
            row.update(round=r, drawable_id=i, iosurface_id=surface)
            data["timeline"].append(row)
            data["frames"].append([r, i, 10, 10.020+i*.01])
        result = trace.replay(data)
        result["context"] = dict(frame_join=False, kernel={}, xctrace={})
        self.assertEqual(result["frames"][0]["drawable_id"], 0)
        self.assertEqual(result["frames"][2]["previous_surface_index"], 0)
        report = trace.summary(result)
        self.assertEqual(report["maximum_drawable_count"], 3)
        self.assertIs(report["display_sync_enabled"], False)
        reuse = report["timing_ms"]["surface_presented_to_acquired"]
        self.assertEqual(reuse["n"], 1)
        self.assertAlmostEqual(reuse["median"], 4)
        data["frames"][0][-1] = 0
        self.assertNotIn("previous_surface_index", trace.replay(data)["frames"][2])

    def test_kernel_cadence(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            (root/"frames.json").write_text(json.dumps(recording()))
            def snapshot(name, **changes):
                counters = dict(epoch=1, scan_n=100, flip_n=10, flip_dhw1=6,
                                flip_dhw2=3, flip_dhw_gt2=1)
                counters.update(changes)
                raw = " ".join(f"{k}={v}" for k, v in counters.items() if v is not None)
                (root/name).write_text(json.dumps({"intelxefb_frame_trace_summary": raw}))
            snapshot("T0.json")
            after = dict(scan_n=120, flip_n=15, flip_dhw1=7, flip_dhw2=6, flip_dhw_gt2=2)
            snapshot("T1.json", **after)
            cadence = trace.summary(trace.analyze(root))["kernel_cadence"]
            self.assertEqual(cadence, dict(status="available", scan_n=20, flip_n=5,
                             flip_dhw1=1, flip_dhw2=3, flip_dhw_gt2=1, double_refresh_ratio=.6))
            for change in (dict(epoch=2), dict(epoch=None), dict(scan_n=99), dict(scan_n=100),
                           dict(flip_dhw2=None), dict(flip_dhw1=8), dict(flip_n=10)):
                with self.subTest(change=change):
                    snapshot("T1.json", **{**after, **change})
                    cadence = trace.summary(trace.analyze(root))["kernel_cadence"]
                    self.assertEqual(cadence["status"], "unavailable")
                    self.assertIsNone(cadence["double_refresh_ratio"])

    def test_startup_only_with_valid_first_presentation(self):
        data = recording()
        for stamp in (None, 0, 1, -1):
            data.update(main_entry=1, first_presented=stamp)
            self.assertIsNone(trace.replay(data)["main_to_first_presented_ms"])
        data["first_presented"] = 1.125
        self.assertEqual(trace.replay(data)["main_to_first_presented_ms"], 125)

    def test_initial_latency_alone_is_not_a_skipped_refresh(self):
        data = recording()
        data["timeline"][0]["gpu_end"] = 0
        result = trace.replay(data)
        result["context"] = dict(frame_join=False, kernel={}, xctrace={"probe": {"count": 0}})
        report = trace.summary(result)
        self.assertFalse(report["review_timing"])
        self.assertFalse(report["frame_join"])
        self.assertEqual(report["kernel"], "UNVERIFIED")
        self.assertNotIn("gpu", report["timing_ms"])
        self.assertNotIn("surface_presented_to_acquired", report["timing_ms"])
        self.assertIsNone(report["display_sync_enabled"])
        self.assertAlmostEqual(report["timing_ms"]["next_drawable"]["median"], 2)
        self.assertEqual(report["long_intervals"], 0)
        self.assertAlmostEqual(report["start_to_first_ms"][0], 20)
        self.assertNotIn("interval", report["timing_ms"])

    def test_legacy(self):
        rows = [[r, i, r*3, r*3+(i+1)/120] for r in range(6) for i in range(240)]
        rows[0][-1] = 0
        data = dict(frames=rows[::-1], submitted=len(rows), scale=2)
        result = trace.replay(data)
        self.assertEqual(result["issues"], ["legacy_no_timeline"])
        self.assertEqual(result["long_frames"], [])
        frame = result["frames"][1]
        self.assertEqual(frame["missed"], gate.client(data)["cadence"]["missed"])
        self.assertEqual(frame["interval_kind"], "start_to_first")
        self.assertEqual(frame["stages_ms"], {})
        self.assertIn("spans_gap", frame["issues"])
        self.assertIn("discarded", result["frames"][0]["issues"])

    def test_overlap_and_missing_callbacks(self):
        data = recording()
        data["submitted"] = 2
        data["timeline"].insert(0, sample(1))
        result = trace.replay(data)
        first, second = result["frames"]
        self.assertIn("missing_callback", second["issues"])
        self.assertIsNone(second["interval_ms"])
        self.assertEqual(first["issues"], [])
        durations = first["stages_ms"]
        for name, ms in dict(wake_late=1, next_drawable=2, encode_and_prepare=2,
                             commit_call=1, commit_entry_to_gpu=.5, gpu=2.5,
                             gpu_end_to_presented=11, target_to_presented=20).items():
            self.assertAlmostEqual(durations[name], ms)

    def test_bad_times(self):
        for change, issue in [
                (dict(completed=None), "missing_completion"),
                (dict(completed=False), "command_failed"),
                (dict(gpu_end=0), "missing_or_invalid_gpu_time"),
                (dict(gpu_end=float("nan")), "missing_or_invalid_gpu_time"),
                (dict(gpu_start=10.005), "inconsistent_gpu_time"),
                (dict(gpu_end=10.021), "inconsistent_gpu_time")]:
            data = recording()
            data["timeline"][0].update(change)
            frame = trace.replay(data)["frames"][0]
            self.assertIn(issue, frame["issues"])
            self.assertNotIn("gpu", frame["stages_ms"])
            json.dumps(frame, allow_nan=False)
        data = recording()
        data["timeline"][0]["wake"] = 9
        frame = trace.replay(data)["frames"][0]
        self.assertIn("inconsistent_cpu_time", frame["issues"])
        self.assertNotIn("wake_late", frame["stages_ms"])
        data["frames"][0][-1] = -1
        self.assertFalse(trace.replay(data)["long_frames"])

    def test_cli_and_context(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            path = root/"frames.json"
            def run(name):
                p = subprocess.run([sys.executable, "-B", HERE/"frame_timeline.py", name],
                                   capture_output=True, text=True)
                self.assertFalse(p.stderr)
                return p.returncode, json.loads(p.stdout)
            path.write_text(json.dumps(recording()))
            (root/"T0.json").write_text("invalid")
            code, result = run(root)
            self.assertEqual(code, 0)
            self.assertEqual(run(path), (code, result))
            self.assertFalse(result["context"]["frame_join"])
            for source in ("kernel", "xctrace"):
                self.assertEqual(result["context"][source]["status"], "UNVERIFIED")
            for name in ("frames", "timeline"):
                data = recording()
                data[name] *= 2
                path.write_text(json.dumps(data))
                self.assertEqual(run(root)[0], 2)
            path.write_text("{")
            self.assertIn("error", run(root)[1])

    def test_recompute_long_frames_and_reject_invalid_cadence(self):
        data = recording()
        data["submitted"] = 2
        data["frames"].append([0, 1, 10, 10.037])
        data["timeline"].append(sample(1))
        report = trace.replay(data)
        delta = dict(scan_n=2, flip_n=1, flip_dhw1=0, flip_dhw2=1, flip_dhw_gt2=0)
        report["context"] = dict(frame_join=False, kernel=dict(evidence=dict(delta=delta)),
                                 xctrace=dict(probe=dict(count=0)))
        report["long_frames"] = []
        report["frames"].reverse()
        for frame in report["frames"]:
            frame["missed"] = 0
            frame.pop("interval_kind")
        result = trace.summary(trace.validate_report(report))
        self.assertEqual(len(report["long_frames"]), 1)
        self.assertEqual(report["long_frames"][0]["index"], 1)
        self.assertEqual(result["timing_ms"]["interval"]["n"], 1)
        self.assertAlmostEqual(result["timing_ms"]["interval"]["p99"], 17)
        self.assertEqual(result["long_intervals"], 1)
        self.assertEqual(result["missed_estimate"], 1)
        self.assertTrue(result["review_timing"])
        self.assertEqual(result["kernel_cadence"]["double_refresh_ratio"], 1)
        for bad in (dict(flip_dhw1=-1, flip_dhw2=2), dict(flip_dhw2=2), dict(scan_n=-1),
                    dict(flip_n=True), dict(flip_dhw2=1.0)):
            report["context"]["kernel"]["evidence"]["delta"] = dict(delta, **bad)
            with self.assertRaises(ValueError):
                trace.validate_report(report)

    def test_analyzed_report_roundtrip_and_validation(self):
        data = recording()
        data["timeline"][0].update(drawable_id=0, iosurface_id=8, presented_callback=10.021)
        row = sample(1)
        for field in (*trace.CPU, "gpu_start", "gpu_end"):
            row[field] += .01
        row.update(drawable_id=1, iosurface_id=8)
        data["timeline"].append(row)
        data["frames"].append([0, 1, 10, 10.031])
        data["submitted"] = 2

        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            (root / "frames.json").write_text(json.dumps(data))
            (root / "T0.json").write_text(json.dumps({
                "intelxefb_frame_trace_summary": "epoch=1 scan_n=100 flip_n=10 flip_dhw1=8 flip_dhw2=2 flip_dhw_gt2=0"
            }))
            (root / "T1.json").write_text(json.dumps({
                "intelxefb_frame_trace_summary": "epoch=1 scan_n=120 flip_n=15 flip_dhw1=11 flip_dhw2=3 flip_dhw_gt2=1"
            }))

            def run_cli(*args):
                p = subprocess.run([sys.executable, "-B", HERE / "frame_timeline.py", *args],
                                   capture_output=True, text=True)
                self.assertFalse(p.stderr)
                return p.returncode, json.loads(p.stdout)

            code_raw, raw_report = run_cli(root / "frames.json")
            self.assertEqual(code_raw, 0)
            report_path = root / "frame_timeline.json"
            report_path.write_text(json.dumps(raw_report, allow_nan=False))

            code_from_frames, sum_from_frames = run_cli(root / "frames.json", "--summary")
            code_from_report, sum_from_report = run_cli(report_path, "--summary")
            self.assertEqual((code_from_frames, code_from_report), (0, 0))
            self.assertEqual(sum_from_report, sum_from_frames)
            self.assertEqual(sum_from_report["timing_ms"]["surface_presented_to_acquired"]["negative_count"], 1)
            self.assertEqual(sum_from_report["kernel_cadence"]["status"], "available")

            # Standalone frame_timeline.json without sibling frames.json/T0/T1 still summarizes cleanly.
            isolated = root / "standalone"
            isolated.mkdir()
            standalone_report = isolated / "frame_timeline.json"
            standalone_report.write_text(report_path.read_text())
            self.assertEqual(run_cli(standalone_report, "--summary"), (0, sum_from_frames))
            self.assertEqual(run_cli(isolated, "--summary"), (0, sum_from_frames))

            # Malformed schema-1 reports must fail with rc=2 and error.
            bad_cases = [
                {**raw_report, "frames": [{k: v for k, v in raw_report["frames"][0].items() if k != "interval_ms"}]},
                *({**raw_report, "context": {**raw_report["context"], **change}} for change in (
                    dict(kernel=dict(evidence=None)), dict(kernel=dict(evidence=dict(delta=None))),
                    dict(xctrace=dict(probe=None)), dict(xctrace=dict(probe=dict(count=-1))),
                    dict(kernel=dict(evidence=dict(delta=dict(scan_n=2, flip_n=1, flip_dhw1=-1,
                                                              flip_dhw2=2, flip_dhw_gt2=0)))))),
                {**raw_report, "schema": 2},
                {**raw_report, "frames": []},
                {**raw_report, "frames": [raw_report["frames"][0], raw_report["frames"][0]]},
                {**raw_report, "frames": [{**raw_report["frames"][0], "stages_ms": {"gpu": True}}]},
                {**raw_report, "frames": [{**raw_report["frames"][0], "interval_ms": -1.0}]},
                {**raw_report, "context": {}},
                {"frames": [{"round": 0}], "submitted": 1},  # raw recording without schema still rejects dict row
            ]
            for idx, bad in enumerate(bad_cases):
                with self.subTest(case=idx):
                    bad_path = root / f"bad_{idx}.json"
                    bad_path.write_text(json.dumps(bad))
                    rc, out = run_cli(bad_path, "--summary")
                    self.assertEqual(rc, 2)
                    self.assertIn("error", out)
