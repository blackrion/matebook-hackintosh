"""Replay 120 Hz recordings, or explicitly capture a visible burst without Instruments."""
import argparse
import json
import math
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

import native_mac_gate as gate

CPU = ("target", "wake", "acquire", "acquired", "commit", "committed")
STAGES = ("wake_late", "wake_to_draw", "next_drawable", "encode_and_prepare", "commit_call")


def valid(t):
    return type(t) in (float, int) and 0 <= t < 1e12 and math.isfinite(t)


def key(r, i):
    if type(r) is not int or type(i) is not int or not 0 <= r < 6 or i < 0:
        raise ValueError("invalid round/index")
    return r, i


def index_rows(data):
    if not isinstance(data, dict) or not isinstance(data.get("frames"), list):
        raise ValueError("expected frames array")
    if type(data.get("submitted")) is not int or data["submitted"] <= 0:
        raise ValueError("invalid submitted count")
    callbacks, samples = {}, {}
    for row in data["frames"]:
        if not isinstance(row, list) or len(row) != 4:
            raise ValueError("invalid callback row")
        k = key(*row[:2])
        if k in callbacks:
            raise ValueError(f"duplicate callback {k}")
        callbacks[k] = row[2:]
    rows = data.get("timeline", [])
    if not isinstance(rows, list):
        raise ValueError("expected timeline array")
    for row in rows:
        if not isinstance(row, dict):
            raise ValueError("invalid sample")
        k = key(row.get("round"), row.get("index"))
        if k in samples:
            raise ValueError(f"duplicate sample {k}")
        samples[k] = row
    if not callbacks and not samples:
        raise ValueError("empty recording")
    return callbacks, samples


def stages(row, origin, stamp, issues):
    if not row:
        issues.append("missing_timeline")
        return {}, {}
    times = {name: row.get(name) for name in (*CPU, "gpu_start", "gpu_end")}
    durations = {}
    cpu = [times[name] for name in CPU]
    if not all(map(valid, cpu)):
        issues.append("missing_or_invalid_cpu_time")
    elif cpu != sorted(cpu) or cpu[0] < origin or (stamp and cpu[-2] > stamp):
        issues.append("inconsistent_cpu_time")
    else:
        durations.update({name: (b-a)*1000 for name, a, b in zip(STAGES, cpu, cpu[1:])})
        if stamp:
            durations["target_to_presented"] = (stamp-cpu[0])*1000
    start, end = times["gpu_start"], times["gpu_end"]
    if row.get("completed") is not True:
        issues.append("command_failed" if row.get("completed") is False else "missing_completion")
    elif not valid(start) or not valid(end) or not start or not end:
        issues.append("missing_or_invalid_gpu_time")
    elif start < origin or end < start or (stamp and end > stamp) or (
            valid(times["commit"]) and start < times["commit"]):
        issues.append("inconsistent_gpu_time")
    else:
        if durations:
            durations["commit_entry_to_gpu"] = (start-times["commit"])*1000
        durations["gpu"] = (end-start)*1000
        if stamp:
            durations["gpu_end_to_presented"] = (stamp-end)*1000
    return {k: v if valid(v) else None for k, v in times.items()}, durations


def replay(data):
    callbacks, samples = index_rows(data)
    keys = sorted(callbacks.keys() | samples.keys())
    issues, frames, long_frames = [], [], []
    if len(keys) != data["submitted"]:
        issues.append("submitted_count_mismatch")
    if len(callbacks) != data["submitted"]:
        issues.append("callback_count_mismatch")
    if "timeline" not in data:
        issues.append("legacy_no_timeline")
    clock_ok = data.get("clock") == "CACurrentMediaTime"
    if samples and not clock_ok:
        issues.append("unknown_timeline_clock")
    for r in range(6):
        indices = [i for rr, i in keys if rr == r]
        if not indices:
            issues.append(f"missing_round_{r}")
            continue
        origin = previous = None
        surface_presented = {}
        expected = shown = 0
        gap = False
        previous_index = None
        for i in indices:
            row = samples.get((r, i), {})
            callback = callbacks.get((r, i))
            start, stamp = callback or (row.get("origin"), None)
            flags = []
            if i != expected:
                surface_presented.clear()
                flags.append("index_gap")
                gap = True
            expected = i+1
            if origin is None and valid(start):
                origin = previous = start
            if not valid(start) or start != origin or (row and (
                    not valid(row.get("origin")) or row["origin"] != start)):
                flags.append("invalid_origin")
                stamp = None
                row = {}
            elif not callback:
                flags.append("missing_callback")
            elif not valid(stamp) or (stamp and stamp <= previous):
                flags.append("invalid_presented_time")
                stamp = None
            elif not stamp:
                flags.append("discarded")
            times, durations = stages(row if clock_ok else {}, origin, stamp, flags)
            arrival = row.get("presented_callback") if clock_ok and callback else None
            if arrival is not None:
                if not valid(arrival) or arrival < origin or (
                        times.get("commit") is not None and arrival < times["commit"]):
                    flags.append("invalid_presentation_callback")
                    arrival = None
                else:
                    times["presented_callback"] = arrival
                    if stamp:
                        durations["presented_to_callback"] = (arrival-stamp)*1000
            item = dict(round=r, index=i, origin=origin, presented=stamp, times_s=times,
                        stages_ms=durations, issues=flags, interval_ms=None)
            drawable, surface = row.get("drawable_id"), row.get("iosurface_id")
            if type(drawable) is int and 0 <= drawable < 2**64:
                item["drawable_id"] = drawable
            if type(surface) is int and 0 < surface < 2**32:
                item["iosurface_id"] = surface
                prior = surface_presented.get(surface)
                if prior and "next_drawable" in durations:
                    prior_index, prior_stamp, prior_arrival = prior
                    item["previous_surface_index"] = prior_index
                    durations["surface_presented_to_acquired"] = (times["acquired"]-prior_stamp)*1000
                    if prior_arrival is not None:
                        durations["surface_callback_to_acquired"] = (times["acquired"]-prior_arrival)*1000
                surface_presented[surface] = (i, stamp, arrival) if stamp else None
            else:
                surface_presented.clear()
            if stamp:
                interval = (stamp-previous)*1000
                if gap:
                    flags.append("spans_gap")
                item.update(interval_ms=interval, previous_index=previous_index,
                            phase="first" if shown < 3 else "steady",
                            missed=max(0, math.floor(interval*.12+.5)-1))
                if item["missed"]:
                    long_frames.append(item)
                shown += 1
                previous, previous_index, gap = stamp, i, False
            else:
                gap = True
            frames.append(item)
        if shown < 4 or previous-origin < 1.98:
            issues.append(f"incomplete_round_{r}")
    main, first = data.get("main_entry"), data.get("first_presented")
    startup_ms = (first-main)*1000 if clock_ok and valid(main) and valid(first) and first > main else None
    return dict(schema=1, clock="CACurrentMediaTime" if clock_ok or not samples else None,
                maximum_drawable_count=data.get("maximum_drawable_count"),
                display_sync_enabled=data.get("display_sync_enabled"),
                main_to_first_presented_ms=startup_ms, startup_attempts=data.get("startup_attempts"),
                endpoint="MTLDrawable.presentedTime", nominal_hz=120, long_threshold_ms=12.5,
                submitted=data["submitted"], callbacks=len(callbacks), issues=issues,
                uncertain_frames=sum(bool(f["issues"]) for f in frames),
                frames=frames, long_frames=long_frames)


def kernel_context(root):
    snapshots = []
    for name in ("T0.json", "T1.json"):
        raw = json.loads((root/name).read_text())
        if not isinstance(raw, dict) or any(not isinstance(raw.get(k, ""), str) for k in gate.KEYS):
            raise ValueError("invalid snapshot "+name)
        snapshots.append(raw)
    status, evidence = gate.kernel(*snapshots)
    return dict(status=status, evidence=evidence)


def trace_context(root, pid, presented):
    times = [int(row["start"].text) for row in gate.trace_rows(
        root/"frames.xml", "hitches-frame-lifetimes")]
    if not times or min(times) < 0:
        raise ValueError("missing or invalid trace frame times")
    result = dict(frames=len(times), span_ns=max(times)-min(times))
    if type(pid) is int and pid > 0:
        result["probe"] = gate.trace_result(root, pid, presented)
    else:
        result.update(status="UNVERIFIED", issue="missing_probe_pid")
        durations = [int(row["duration"].text) for row in gate.trace_rows(root/"hitches.xml", "hitches")]
        if any(d <= 0 for d in durations):
            raise ValueError("invalid hitch duration")
        result.update(unattributed_hitches=len(durations), unattributed_total_ns=sum(durations))
    return result


def kernel_cadence(kernel):
    evidence = kernel.get("evidence", {})
    delta = evidence.get("delta", {})
    keys = ("scan_n", "flip_n", "flip_dhw1", "flip_dhw2", "flip_dhw_gt2")
    if kernel.get("issue"):
        reason = kernel["issue"]
    elif evidence.get("reset"):
        reason = "counter_reset"
    elif not all(k in delta for k in keys):
        reason = "missing_counters"
    elif not delta["scan_n"] or not delta["flip_n"]:
        reason = "empty_sample"
    elif sum(delta[k] for k in keys[2:]) != delta["flip_n"]:
        reason = "flip_histogram_mismatch"
    else:
        return dict(status="available", **{k: delta[k] for k in keys},
                    double_refresh_ratio=delta["flip_dhw2"]/delta["flip_n"])
    return dict(status="unavailable", reason=reason, double_refresh_ratio=None)


def summary(report):
    """Keep the full recording on disk. Expose only observed intervals to callers."""
    result = {k: v for k, v in report.items() if k not in ("frames", "long_frames", "context")}
    frames = report["frames"]
    result["long_intervals"] = len(report["long_frames"])
    result["discarded"] = sum("discarded" in f["issues"] for f in frames)
    result["missed_estimate"] = sum(f.get("missed", 0) for f in frames)
    result["timing_ms"] = {}
    for stage in ("interval", *STAGES, "commit_entry_to_gpu", "gpu", "gpu_end_to_presented",
                  "target_to_presented", "surface_presented_to_acquired", "presented_to_callback",
                  "surface_callback_to_acquired"):
        values = [f["interval_ms"] if stage == "interval" else f["stages_ms"].get(stage) for f in frames]
        valid_ms = sorted(v for v in values if v is not None)
        if valid_ms:
            result["timing_ms"][stage] = dict(n=len(valid_ms), median=median(valid_ms),
                                                p95=valid_ms[math.ceil(.95*len(valid_ms))-1])
            if stage in ("surface_presented_to_acquired", "presented_to_callback", "surface_callback_to_acquired"):
                result["timing_ms"][stage]["negative_count"] = sum(v < 0 for v in valid_ms)
    context = report["context"]
    result["frame_join"] = context["frame_join"]
    result["kernel"] = context["kernel"].get("status", "UNVERIFIED")
    result["kernel_cadence"] = kernel_cadence(context["kernel"])
    result["xctrace_hitches"] = context["xctrace"].get("probe", {}).get("count")
    result["review_timing"] = bool(result["long_intervals"] and result["xctrace_hitches"] == 0)
    return result


def analyze(path):
    path = Path(path)
    if path.is_dir():
        path /= "frames.json"
    data = json.loads(path.read_text())
    report = replay(data)
    presented = sum(bool(f["presented"]) for f in report["frames"])
    context = {"scope": "run_only", "frame_join": False}
    for name, read in (("kernel", lambda: kernel_context(path.parent)),
                       ("xctrace", lambda: trace_context(path.parent, data.get("pid"), presented))):
        try:
            context[name] = read()
            json.dumps(context[name], allow_nan=False)
        except (OSError, ValueError, TypeError, KeyError, OverflowError, ET.ParseError) as exc:
            context[name] = dict(status="UNVERIFIED", issue=str(exc))
    report["context"] = context
    return report


def capture():
    from baseline import compile_probe

    root = Path(tempfile.mkdtemp(prefix="hacktion-trace-", dir="/tmp"))
    print(root, file=sys.stderr, flush=True)
    probe = compile_probe(root, gate.HERE/"scroll_burst_120hz.m")
    with (root/"scroll.log").open("w") as log:
        proc = subprocess.Popen([probe, f"hacktion.trace.{os.getpid()}"], cwd=root, stderr=log)
        try:
            if not gate.wait_for(root/"ready", proc, 12):
                raise ValueError(f"startup failed, see {root}/scroll.log")
            gate.snapshot(root, "T0.json")
            (root/"go").touch()
            if proc.wait(timeout=24):
                raise ValueError(f"probe exit {proc.returncode}, see {root}/scroll.log")
            gate.snapshot(root, "T1.json")
        finally:
            gate.stop(proc)
    return root


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("path", nargs="?", type=Path)
    mode.add_argument("--capture", action="store_true", help="open the scroll window for six bursts")
    parser.add_argument("--summary", action="store_true", help="stage distributions and evidence gaps")
    try:
        args = parser.parse_args()
        root = capture() if args.capture else args.path
        result = analyze(root)
        if args.capture:
            (root/"frame_timeline.json").write_text(json.dumps(result, allow_nan=False))
        report = summary(result) if args.summary else result
        if args.capture:
            report["recording"] = str(root)
        print(json.dumps(report, allow_nan=False))
    except (OSError, ValueError, OverflowError, RecursionError, subprocess.SubprocessError) as exc:
        print(json.dumps({"error": str(exc)}))
        sys.exit(2)
