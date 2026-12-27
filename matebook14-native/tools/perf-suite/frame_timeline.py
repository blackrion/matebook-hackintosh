"""Replay 120 Hz recordings, or explicitly capture a visible burst without Instruments."""
import argparse
from contextlib import contextmanager
from bisect import bisect_left, bisect_right
from collections import defaultdict
import json
import math
import os
import select
from pathlib import Path
from statistics import median
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from deadline_trace import (
    PRESENT,
    PRODUCER,
    SHARED,
    deadline_stats,
    deadlines,
    sample_deadlines,
    trace_table,
)
import native_mac_gate as gate
from v2_join import V2_HEADER, V2_ROWS, completion_segments, join_v2, read_v2

CPU = ("target", "wake", "acquire", "acquired", "commit", "committed")
STAGES = ("wake_late", "wake_to_draw", "next_drawable", "encode_and_prepare", "commit_call")
SCENES = ("desktop", "plain", "text", "scroll", "material")


def valid(t):
    return type(t) in (float, int) and 0 <= t < 1e12 and math.isfinite(t)


def finite_number(t):
    return type(t) in (float, int) and math.isfinite(t)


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


def missed_refreshes(interval_ms):
    return max(0, math.floor(interval_ms * .12 + .5) - 1) if interval_ms is not None else 0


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
                            interval_kind="cadence" if shown else "start_to_first",
                            phase="first" if shown < 3 else "steady",
                            missed=missed_refreshes(interval) if shown else 0)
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
                visibility=data.get("visibility"),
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


def _object(parent, name):
    value = parent.get(name, {})
    if not isinstance(value, dict):
        raise ValueError(f"expected object for {name}")
    return value


def kernel_cadence(kernel, *, strict=False):
    evidence = _object(kernel, "evidence")
    delta = _object(evidence, "delta")
    keys = ("scan_n", "flip_n", "flip_dhw1", "flip_dhw2", "flip_dhw_gt2")
    if any(type(delta[k]) is not int or delta[k] < 0 for k in keys if k in delta):
        raise ValueError("invalid cadence counter")
    mismatch = (all(k in delta for k in keys[1:])
                and sum(delta[k] for k in keys[2:]) != delta["flip_n"])
    if strict and mismatch:
        raise ValueError("flip histogram mismatch")
    if kernel.get("issue"):
        reason = kernel["issue"]
    elif evidence.get("reset"):
        reason = "counter_reset"
    elif not all(k in delta for k in keys):
        reason = "missing_counters"
    elif not delta["scan_n"] or not delta["flip_n"]:
        reason = "empty_sample"
    elif mismatch:
        reason = "flip_histogram_mismatch"
    else:
        ratio = delta["flip_dhw2"] / delta["flip_n"]
        if not 0 <= ratio <= 1:
            raise ValueError("invalid double refresh ratio")
        return dict(status="available", **{k: delta[k] for k in keys}, double_refresh_ratio=ratio)
    return dict(status="unavailable", reason=reason, double_refresh_ratio=None)


def summary(report):
    """Keep the full recording on disk. Expose only observed intervals to callers."""
    result = {k: v for k, v in report.items() if k not in ("frames", "long_frames", "context")}
    frames = report["frames"]
    result["visible_120hz"] = (gate.probes.visible_120hz(report, report["submitted"], 12)
                               if report.get("visibility") is not None else None)
    result["scene"] = report["context"].get("scene")
    if "ring_coverage" in report["context"]:
        result["ring_coverage"] = report["context"]["ring_coverage"]
        for name in ("nmx_fb_join", "surface_fence_join"):
            result[name + "_count"] = len(report["context"].get(name, {}).get("matches", []))
        result["join_rejections"] = report["context"].get("join_rejections", {})
    # Schema 1 kept the time from each burst's origin to its first picture
    # in interval_ms. There is no previous presentation at that boundary.
    starts = [f for f in frames if f.get("interval_kind") == "start_to_first"]
    cadence = [f for f in frames if f.get("interval_kind") == "cadence"]
    result["start_to_first_ms"] = [f["interval_ms"] for f in sorted(starts, key=lambda f: f["round"])]
    missed = [missed_refreshes(f["interval_ms"]) for f in cadence]
    result["long_intervals"] = sum(n > 0 for n in missed)
    result["discarded"] = sum("discarded" in f["issues"] for f in frames)
    result["missed_estimate"] = sum(missed)
    result["timing_ms"] = {}
    for stage in ("interval", *STAGES, "commit_entry_to_gpu", "gpu", "gpu_end_to_presented",
                  "target_to_presented", "surface_presented_to_acquired", "presented_to_callback",
                  "surface_callback_to_acquired"):
        values = ([f["interval_ms"] for f in cadence] if stage == "interval"
                  else [f["stages_ms"].get(stage) for f in frames])
        valid_ms = sorted(v for v in values if v is not None)
        if valid_ms:
            result["timing_ms"][stage] = dict(n=len(valid_ms), median=median(valid_ms),
                                                p95=valid_ms[math.ceil(.95*len(valid_ms))-1],
                                                p99=valid_ms[math.ceil(.99*len(valid_ms))-1], maximum=valid_ms[-1])
            if stage in ("surface_presented_to_acquired", "presented_to_callback", "surface_callback_to_acquired"):
                result["timing_ms"][stage]["negative_count"] = sum(v < 0 for v in valid_ms)
    context = report["context"]
    result["frame_join"] = context["frame_join"]
    result["kernel"] = context["kernel"].get("status", "UNVERIFIED")
    result["kernel_cadence"] = kernel_cadence(context["kernel"])
    result["xctrace_hitches"] = _object(context["xctrace"], "probe").get("count")
    result["review_timing"] = bool(result["long_intervals"] and result["xctrace_hitches"] == 0)
    return result


EVENT = struct.Struct("<8Q")
EVENT_NAMES = ("", "commit_enter", "pending_mark_sent", "vk_submit_enter", "vk_submit_exit",
               "fence_wait_enter", "fence_wait_exit", "finish_exec_enter", "present_enqueue",
               "present_exec_start", "present_exec_end", "surface_ready_sent",
               "drawable_presented_cb", "pending_mark_enter", "submit_begin")


def join_driver(report, path, pid):
    """Read a quiescent NVMTLFrameTrace ring after probe exit. Never join by proximity."""
    raw = path.read_bytes()
    if len(raw) < EVENT.size or len(raw) % EVENT.size:
        raise ValueError("truncated driver trace")
    version, capacity, owner, *_ = EVENT.unpack_from(raw)
    if version != 1 or not capacity or owner != pid or len(raw) != (capacity+1)*EVENT.size:
        raise ValueError("driver trace version, size or pid mismatch")
    groups = defaultdict(list)
    commits = []
    count = newest = 0
    for slot, event in enumerate(EVENT.iter_unpack(memoryview(raw)[EVENT.size:])):
        serial, ns, cb, kind, sid, token, retries, status = event
        if serial in (0, 2**64-1):
            continue
        if (serial-1) % capacity != slot or not 0 < kind < len(EVENT_NAMES):
            raise ValueError("invalid driver event")
        count += 1
        newest = max(newest, serial)
        if cb:
            groups[cb].append(event)
            if kind == 1:
                commits.append((ns/1e9, cb))
    commits.sort()
    times = [t for t, cb in commits]
    used = set()
    for frame in report["frames"]:
        cpu = frame["times_s"]
        if not all(valid(cpu.get(k)) for k in ("commit", "committed")):
            continue
        lo, hi = bisect_left(times, cpu["commit"]), bisect_right(times, cpu["committed"])
        if hi != lo+1:
            continue
        cb = commits[lo][1]
        events = sorted(groups[cb])
        surfaces = [e[4] for e in events if e[3] == 12 and e[4]]
        if cb in used or surfaces != [frame.get("iosurface_id")]:
            continue
        used.add(cb)
        stamps = {}
        marks = []
        for _, ns, _, kind, sid, token, retries, status in events:
            name = EVENT_NAMES[kind]
            if kind in (2, 11):
                marks.append(dict(event=name, ns=ns, iosurface_id=sid, mark_token=token,
                                  ready_retry_count=retries, status=status))
                if status or sid != surfaces[0]:
                    continue
            if name.endswith("_exit") or name not in stamps:
                stamps[name] = ns/1e9
        frame.update(cb_id=cb, driver_s=stamps, marks=marks)
        points = {**cpu, **stamps, "presented": frame["presented"] or None}
        if "gpu" not in frame["stages_ms"]:
            points["gpu_start"] = points["gpu_end"] = None
        # Metal GPU timestamps are calibrated estimates. Preserve signed offsets
        # for diagnosis, but never count an impossible ordering as elapsed time.
        if (points.get("gpu_end") and stamps.get("fence_wait_exit") and
                points["gpu_end"] > stamps["fence_wait_exit"]):
            frame["gpu_after_fence_us"] = (points["gpu_end"]-stamps["fence_wait_exit"])*1e6
        chain = ("acquire", "acquired", "commit", "commit_enter", "submit_begin",
                 "vk_submit_enter", "vk_submit_exit", "gpu_start", "gpu_end", "fence_wait_exit",
                 "finish_exec_enter", "present_enqueue", "present_exec_start", "present_exec_end",
                 "presented", "drawable_presented_cb")
        pairs = [*zip(chain, chain[1:]), ("fence_wait_enter", "fence_wait_exit"),
                 ("present_exec_end", "drawable_presented_cb"), ("surface_ready_sent", "presented")]
        frame["driver_us"] = {a+"_to_"+b: (points[b]-points[a])*1e6 for a, b in pairs
                              if valid(points.get(a)) and valid(points.get(b))}
    report["driver"] = dict(events=count, joined=len(used), lost=newest-count, pid=pid,
                            gpu_after_fence=sum("gpu_after_fence_us" in f for f in report["frames"]))


def validate_report(data):
    """Validate an already-analyzed schema-1 frame_timeline.json report."""
    if not isinstance(data, dict):
        raise ValueError("expected report object")
    if type(data.get("schema")) is not int or data["schema"] != 1:
        raise ValueError(f"unsupported report schema: {data.get('schema')!r}")
    if type(data.get("submitted")) is not int or data["submitted"] <= 0:
        raise ValueError("invalid submitted count")
    if not isinstance(data.get("issues"), list):
        raise ValueError("expected issues array")
    frames = data.get("frames")
    if not isinstance(frames, list) or not frames:
        raise ValueError("expected non-empty report frames array")
    seen = set()
    for frame in frames:
        if not isinstance(frame, dict):
            raise ValueError("invalid report frame")
        k = key(frame.get("round"), frame.get("index"))
        if k in seen:
            raise ValueError(f"duplicate report frame {k}")
        seen.add(k)
        if not isinstance(frame.get("issues"), list):
            raise ValueError("invalid frame issues")
        stage_map = frame.get("stages_ms")
        if not isinstance(stage_map, dict) or any(
            not isinstance(name, str) or not finite_number(val)
            for name, val in stage_map.items()
        ):
            raise ValueError("invalid frame stages_ms")
        if "interval_ms" not in frame:
            raise ValueError("missing frame interval_ms")
        interval = frame["interval_ms"]
        if (interval is None and frame.get("presented")) or (interval is not None and (not valid(interval) or not interval)):
            raise ValueError("invalid frame interval_ms")
        missed = frame.get("missed", 0)
        if type(missed) is not int or missed < 0:
            raise ValueError("invalid frame missed count")
    # Upgrade earlier recordings from the raw ordered observations. Never
    # trust a cached classification or use JSON order to identify a burst.
    started = set()
    for frame in sorted(frames, key=lambda f: (f["round"], f["index"])):
        if frame["interval_ms"] is None:
            frame.pop("interval_kind", None)
            frame.pop("missed", None)
            continue
        first = frame["round"] not in started
        started.add(frame["round"])
        frame["interval_kind"] = "start_to_first" if first else "cadence"
        frame["missed"] = 0 if first else missed_refreshes(frame["interval_ms"])
    long_frames = data.get("long_frames")
    if not isinstance(long_frames, list) or any(not isinstance(f, dict) for f in long_frames):
        raise ValueError("expected long_frames array")
    context = data.get("context")
    if (not isinstance(context, dict) or type(context.get("frame_join")) is not bool
            or not isinstance(context.get("kernel"), dict)
            or not isinstance(context.get("xctrace"), dict)):
        raise ValueError("invalid report context")
    kernel_cadence(context["kernel"], strict=True)
    probe = _object(context["xctrace"], "probe")
    if "count" in probe and (type(probe["count"]) is not int or probe["count"] < 0):
        raise ValueError("invalid xctrace hitch count")
    data["long_frames"] = [f for f in frames if f.get("missed")]
    return data


def analyze(path):
    path = Path(path)
    if path.is_dir():
        frames_path = path / "frames.json"
        timeline_path = path / "frame_timeline.json"
        path = frames_path if frames_path.exists() or not timeline_path.exists() else timeline_path
    data = json.loads(path.read_text())
    if isinstance(data, dict) and "schema" in data:
        return validate_report(data)
    report = replay(data)
    driver = path.with_name("driver.bin")
    if driver.exists():
        join_driver(report, driver, data.get("pid"))
    presented = sum(bool(f["presented"]) for f in report["frames"])
    context = {"scope": "run_only", "frame_join": False}
    scene = path.with_name("scene.json")
    if scene.is_file():
        context["scene"] = json.loads(scene.read_text())
    for name, read in (("kernel", lambda: kernel_context(path.parent)),
                       ("xctrace", lambda: trace_context(path.parent, data.get("pid"), presented))):
        try:
            context[name] = read()
            json.dumps(context[name], allow_nan=False)
        except (OSError, ValueError, TypeError, KeyError, OverflowError, ET.ParseError) as exc:
            context[name] = dict(status="UNVERIFIED", issue=str(exc))
    join_v2(path.parent, context)
    report["context"] = context
    return report


def validate_scene(scene, record, foreground=None):
    if scene not in SCENES[1:] or not isinstance(record, dict) or record.get("scene") != scene:
        raise ValueError("AppKit scene mismatch")
    v = _object(record, "visibility")
    draws, distance, duration = v.get("draws"), record.get("distance_pt"), record.get("seconds")
    moving = scene in ("scroll", "material")
    if (not gate.probes.visible_120hz(record, draws, 2)
            or not valid(duration) or duration < 13.4 or not valid(distance)
            or (moving and (draws < 2 or distance <= 0))
            or (not moving and (draws != 2 or distance))
            or (scene == "material" and record.get("reduce_transparency") is not False)):
        raise ValueError("AppKit scene not verified: check duration, visibility, motion and transparency")
    if foreground is not None:
        start, end = record.get("start_s"), record.get("end_s")
        frames = foreground.get("frames")
        if (not valid(start) or not valid(end) or abs(end-start-duration) > .001
                or foreground.get("clock") != "CACurrentMediaTime" or not isinstance(frames, list)
                or not frames or any(not isinstance(f, list) or len(f) != 4 or not valid(f[2])
                                     or f[2] < start or f[2] > end or not valid(f[3]) or f[3] > end
                                     for f in frames)):
            raise ValueError("AppKit scene did not cover the foreground presentation window")


@contextmanager
def appkit_scene(root, scene):
    if scene == "desktop":
        yield None
        return
    from system_cts_probe import build
    exe = build("scene", root)
    with (root / "scene.log").open("w") as log:
        proc = subprocess.Popen([exe, scene], cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=log, text=True)
        try:
            if not select.select([proc.stdout], [], [], 10)[0] or proc.stdout.readline().strip() != "ready":
                raise ValueError(f"AppKit scene did not become visible, see {root}/scene.log")
            yield proc
            output, _ = proc.communicate("s", timeout=5)
            if proc.returncode:
                raise ValueError(f"AppKit scene exit {proc.returncode}, see {root}/scene.log")
            record = json.loads(output)
            (root / "scene.json").write_text(json.dumps(record, allow_nan=False))
            validate_scene(scene, record, json.loads((root / "frames.json").read_text()))
        finally:
            gate.stop(proc)
            proc.stdin.close()
            proc.stdout.close()


def capture(candidate=None, scene="desktop"):
    root = Path(tempfile.mkdtemp(prefix="hacktion-trace-", dir=os.getenv("TMPDIR") if candidate else "/tmp"))
    print(root, file=sys.stderr, flush=True)
    src = gate.TOOLS / gate.probes.source_path("startup")
    try:
        from hacktion_lib.probes import _cached_native_probe, default_probe_cache_dir
        rc, probe = _cached_native_probe(src, default_probe_cache_dir())
        if rc != 0:
            raise ValueError(f"compile failed: {src.name}")
    except ImportError:
        from baseline import compile_probe
        probe = compile_probe(root, src)
    env = os.environ.copy()
    if candidate:
        bundle = candidate.resolve(strict=True)
        env.update(NVMTL_PROBE_BUNDLE=str(bundle), NVMTL_FRAME_TRACE_PATH=str(root/"driver.bin"),
                   DYLD_LIBRARY_PATH=os.pathsep.join(filter(None, [str(bundle/"Contents/MacOS"),
                                                               env.get("DYLD_LIBRARY_PATH")])),
                   DYLD_PRINT_LIBRARIES="1", TMPDIR=str(root)+"/")
    with appkit_scene(root, scene) as background, (root/"scroll.log").open("w") as log:
        proc = subprocess.Popen([probe, f"hacktion.trace.{os.getpid()}"], cwd=root, stderr=log, env=env)
        try:
            if not gate.wait_for(root/"ready", proc, 12):
                raise ValueError(f"startup failed, see {root}/scroll.log")
            if background:
                background.stdin.write("g")
                background.stdin.flush()
                if (not select.select([background.stdout], [], [], 5)[0]
                        or background.stdout.readline().strip() != "started"):
                    raise ValueError(f"AppKit scene start not confirmed, see {root}/scene.log")
            gate.snapshot(root, "T0.json")
            (root/"go").touch()
            if proc.wait(timeout=24):
                raise ValueError(f"probe exit {proc.returncode}, see {root}/scroll.log")
            gate.snapshot(root, "T1.json")
            if candidate and not (root/"driver.bin").exists():
                raise ValueError("candidate did not create a driver trace")
        finally:
            gate.stop(proc)
    return root


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("path", nargs="?", type=Path)
    mode.add_argument("--capture", action="store_true", help="open the scroll window for six bursts")
    mode.add_argument("--deadline-seconds", type=float, help="read system deadline rings for N seconds")
    mode.add_argument("--deadline-traces", nargs=2, type=Path, metavar=("PRESENT", "PRODUCER"),
                      help="replay two sysctl -n text snapshots")
    parser.add_argument("--candidate", type=Path, help="probe an isolated NVMTLDriver.bundle with --capture")
    parser.add_argument("--scene", choices=SCENES, help="background behind the probe: desktop, opaque window, text, scrolling text or scrolling text with an AppKit material")
    parser.add_argument("--summary", action="store_true", help="stage distributions and evidence gaps")
    try:
        args = parser.parse_args()
        if args.candidate and not args.capture:
            parser.error("--candidate requires --capture")
        if args.scene and not args.capture:
            parser.error("--scene requires --capture")
        if args.deadline_seconds is not None or args.deadline_traces:
            result = (deadlines(*(p.read_text() for p in args.deadline_traces))
                      if args.deadline_traces else sample_deadlines(args.deadline_seconds))
            if args.summary:
                del result["frames"]
            print(json.dumps(result, allow_nan=False))
            sys.exit(0)
        root = capture(args.candidate, scene=args.scene or "desktop") if args.capture else args.path
        result = analyze(root)
        if args.candidate and not result.get("driver", {}).get("joined"):
            raise ValueError("no verified candidate frames")
        if args.capture:
            (root/"frame_timeline.json").write_text(json.dumps(result, allow_nan=False))
        report = summary(result) if args.summary else result
        if args.capture:
            report["recording"] = str(root)
        print(json.dumps(report, allow_nan=False))
    except (OSError, ValueError, OverflowError, RecursionError, subprocess.SubprocessError) as exc:
        print(json.dumps({"error": str(exc)}))
        sys.exit(2)
