"""Replay 120 Hz recordings, or explicitly capture a visible burst without Instruments."""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
import struct
import json
import math
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import time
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


V2_HEADER = struct.Struct("<8I4Q")
V2_ROWS = {"nmxaccel_present_join_v2": struct.Struct("<12Q"),
           "intelxefb_present_join_v2": struct.Struct("<8Q"),
           "dependency_trace_v2": struct.Struct("<12Q8I"),
           "completion_trace_v2": struct.Struct("<16Q16I")}


def read_v2(path, row):
    """Read one sysctl -b snapshot. A zero or stale retained slot is a torn snapshot."""
    raw = path.read_bytes()
    if len(raw) < 64:
        raise ValueError("short_header")
    magic, version, size, stride, cap, flags, num, den, first, last, dropped, epoch = V2_HEADER.unpack_from(raw)
    if ((magic, version, size, stride, flags, num, den) != (0x32564558, 2, 64, row.size, 0, 1, 1)
            or not epoch or not 0 < cap <= 65536 or len(raw) != 64 + cap*stride
            or first != (max(1, last-cap+1) if last else 0)):
        raise ValueError("invalid_header")
    rows = []
    for seq in range(first, last+1) if last else ():
        values = row.unpack_from(raw, 64 + ((seq-1) % cap)*stride)
        if values[0] != seq:
            raise ValueError("missing_or_overwritten")
        rows.append(values)
    return epoch, dropped, rows


def completion_segments(rows, rejected):
    """Compute intervals in their native clock domains, with no MSI causality claim."""
    samples, observed, waits = [], defaultdict(list), defaultdict(list)
    for r in rows:
        key = r[2], r[22]
        if r[23] not in (11, 12, 13):
            continue
        if not r[21] or r[2] != (r[21] << 32 | r[20]) or r[24] & 6:
            rejected["ambiguous_completion"] += 1
            continue
        if r[23] == 11:
            observed[key].append(r[1])
        elif r[23] == 13:
            if r[24] & 8 and not r[31] and 0 < r[9] <= r[10] <= r[11] <= r[12] <= r[13]:
                waits[key].append(r)
        elif r[30] and not r[24]:
            ticks = [r[31], *r[16:20]]
            delta = [(b-a) & 0xffffffff for a, b in zip(ticks, ticks[1:])]
            if max(delta) >= 1 << 31:
                rejected["invalid_gpu_order"] += 1
                continue
            samples.append(dict(queue=r[2], seq=r[22], submit_to_start_us=delta[0]*1e6/r[30],
                                gpu_us=sum(delta[1:])*1e6/r[30]))
    for key, group in waits.items():
        if len(group) != 1 or len(observed[key]) != 1:
            rejected["non_unique_observation"] += 1
            continue
        r, at = group[0], observed[key][0]
        if r[9] <= at <= r[10]:
            samples.append(dict(queue=key[0], seq=key[1], observed_to_resume_us=(r[10]-at)/1000,
                                client_lock_us=(r[12]-r[11])/1000))
    return samples


def join_v2(root, context):
    """Run-local evidence only. Never infer a compositor edge or join by time."""
    snapshots, rejected = {}, Counter()
    for name, row in V2_ROWS.items():
        path = root/(name+".bin")
        if not path.exists():
            continue
        try:
            epoch, drops, rows = read_v2(path, row)
            snapshots[name] = epoch, rows
            if drops:
                rejected[name+"_dropped"] += drops
        except (OSError, ValueError) as exc:
            rejected[str(exc)] += 1
    if not snapshots and not rejected:
        return
    nmx, fb, deps, jobs = (snapshots.get(k, (None, [])) for k in V2_ROWS)
    flips, fences = [], []
    by_cookie = defaultdict(list)
    for row in fb[1]:
        by_cookie[row[1]].append(row)
    cookies = Counter(r[1] for r in nmx[1])
    tokens = Counter(r[2] for r in nmx[1])
    frames = Counter((r[2], r[4], r[5]) for r in fb[1])
    records = Counter((r[2], r[4], r[3]) for r in fb[1])
    for _, cookie, token, sid, producer, tid, arm, live, marked, settled, status, kind in nmx[1]:
        if not (cookie and token and sid and 0 < arm <= live and not status and kind == 2):
            rejected["invalid_callback"] += 1
            continue
        if cookies[cookie] != 1 or tokens[token] != 1 or len(by_cookie[cookie]) != 1:
            rejected["missing_or_ambiguous_cookie"] += 1
            continue
        _, _, epoch, seq, pipe, hw, present, flags = by_cookie[cookie][0]
        if (not epoch or not seq or pipe >= 4 or hw > 0xffffffff or present != 1
                or not flags & 2048 or flags & ~0xc1f or frames[epoch, pipe, hw] != 1
                or records[epoch, pipe, seq] != 1):
            rejected["invalid_present"] += 1
            continue
        flips.append(dict(cookie=cookie, token=token, sid=sid, epoch=epoch, pipe=pipe,
                          hw_frame=hw, record_seq=seq))

    # Identity here is a particular imported sync object point and its actual
    # source fence. SID alone cannot establish an app or backing instance.
    imports, outputs = defaultdict(list), defaultdict(list)
    def key(r):
        return (r[10], r[11], r[5], *r[12:15])
    for r in deps[1]:
        if r[18] == 1:
            imports[key(r)].append(r)
        elif r[18] == 3:
            outputs[r[10], r[2]].append(r)
    if jobs[0] and jobs[0] != deps[0]:
        rejected["device_epoch_mismatch"] += 1
    else:
        for r in deps[1]:
            if r[18] != 2 or key(r) not in imports:
                continue
            src, dst = imports[key(r)], outputs[r[10], r[2]]
            if len(src) != 1 or len(dst) != 1:
                rejected["ambiguous_dependency"] += 1
                continue
            a, b = src[0], dst[0]
            if (not all((a[4], a[5], a[10], a[11], a[13], r[2], b[16]))
                    or not a[0] < r[0] < b[0] or a[1] > r[1]
                    or a[8] != r[8] or a[8] != (a[13] << 32 | a[12])
                    or b[9] != (b[16] << 32 | b[15])):
                rejected["invalid_dependency"] += 1
                continue
            fences.append(dict(sid=a[4], ticket=a[3], sync=a[11], point=a[5],
                               producer=a[8], seq=a[14], consumer=b[9], out_seq=b[17],
                               same_queue=a[8] == b[9]))
    def evidence(rows):
        return dict(status="VERIFIED" if rows else "UNVERIFIED", matches=rows)
    segments = completion_segments(jobs[1], rejected)
    context.update(nmx_fb_join=evidence(flips), surface_fence_join=evidence(fences),
                   composition_join=dict(status="UNVERIFIED"), join_rejections=dict(rejected),
                   completion_segments=segments,
                   completion_events=dict(Counter(str(r[23]) for r in jobs[1])))


def trace_table(text, required):
    lines = [line.split() for line in text.splitlines() if line.strip()]
    if not lines or not required.issubset(lines[0]) or len(set(lines[0])) != len(lines[0]):
        raise ValueError("invalid deadline trace header")
    rows = []
    for fields in lines[1:]:
        if len(fields) != len(lines[0]):
            raise ValueError("truncated deadline trace")
        rows.append(dict(zip(lines[0], map(int, fields))))
    return rows


SHARED = {"surface", "token", "enter_ns", "deadline_ns", "arm_ns", "live_ns", "cause"}
PRESENT = SHARED | {"ready_ns", "hw_frame", "phase_known", "phase_miss"}
PRODUCER = SHARED | {"marked_ns", "settled_ns", "worker_ready_ns"}


def deadline_stats(frames):
    samples = defaultdict(list)
    for frame in frames:
        for stage, value in frame["stages_us"].items():
            samples[stage].append(value)
    result = {}
    for stage, values in samples.items():
        values.sort()
        n = len(values)
        result[stage] = dict(n=n, p50=median(values), p95=values[math.ceil(.95*n)-1],
                             p99=values[math.ceil(.99*n)-1], max=values[-1])
    return result


def deadlines(present, producer, after_ns=0):
    """System-wide ring evidence. A multi-scan interval alone proves no dropped frame."""
    rows = trace_table(present, PRESENT)
    producers = defaultdict(list)
    for row in trace_table(producer, PRODUCER):
        producers[row["token"]].append(row)
    counts = Counter(row["token"] for row in rows)
    frames, rejected = [], Counter()
    previous = None
    for row in rows:
        token = row["token"]
        scans = None
        if previous and row["live_ns"] > previous["live_ns"]:
            delta = (row["hw_frame"] - previous["hw_frame"]) & 0xffffffff
            if 0 < delta < 2**31:
                scans = delta
        previous = row
        if row["live_ns"] <= after_ns:
            continue
        if token <= 0 or counts[token] != 1 or len(producers[token]) != 1:
            rejected["missing_or_ambiguous_token"] += 1
            continue
        other = producers[token][0]
        if (any(row[k] != other[k] for k in SHARED)
                or row["ready_ns"] != other["worker_ready_ns"]):
            rejected["inconsistent_snapshot"] += 1
            continue
        enter, due, ready, arm, live = (row[k+"_ns"] for k in
                                        ("enter", "deadline", "ready", "arm", "live"))
        mark, settled = other["marked_ns"], other["settled_ns"]
        if not (0 < enter <= ready <= arm <= live and due > 0):
            rejected["invalid_timestamps"] += 1
            continue
        stages = dict(enter_to_due=(due-enter)/1000, worker_ready_to_arm=(arm-ready)/1000,
                      arm_to_live=(live-arm)/1000)
        if 0 < settled <= ready:
            stages.update(settled_overdue=max(0, settled-due)/1000,
                          settled_to_worker_ready=(ready-settled)/1000)
            if 0 < mark <= settled:
                stages["marked_to_settled"] = (settled-mark)/1000
        miss = bool(row["phase_miss"]) if row["phase_known"] else None
        if miss is None:
            category = "unknown_phase"
        elif miss:
            category = {1: "enter_miss", 2: "producer_miss", 3: "arm_miss"}.get(
                row["cause"], "other_miss")
        else:
            category = "multi_scan_no_miss" if scans and scans > 1 else "on_time"
        frames.append(dict(token=token, surface=row["surface"], scans=scans, phase_miss=miss,
                           category=category, cause=row["cause"], stages_us=stages))
    misses = [f for f in frames if f["phase_miss"]]
    return dict(scope="system", joined=len(frames), rejected=dict(rejected),
                categories=dict(Counter(f["category"] for f in frames)), phase_misses=len(misses),
                all_us=deadline_stats(frames), phase_miss_us=deadline_stats(misses), frames=frames)


def sample_deadlines(seconds):
    if not 0 < seconds <= 60:
        raise ValueError("expected 0 < seconds <= 60")
    def snapshot(name):
        return subprocess.check_output(["sysctl", "-n", "debug.nmxaccel_"+name+"_trace"], text=True)
    before = trace_table(snapshot("present"), PRESENT)
    cutoff = max((r["live_ns"] for r in before), default=0)
    time.sleep(seconds)
    present = snapshot("present")
    result = deadlines(present, snapshot("producer"), cutoff)
    result["baseline_overwritten"] = bool(cutoff and not any(
        r["live_ns"] == cutoff for r in trace_table(present, PRESENT)))
    return result


def analyze(path):
    path = Path(path)
    if path.is_dir():
        path /= "frames.json"
    data = json.loads(path.read_text())
    report = replay(data)
    driver = path.with_name("driver.bin")
    if driver.exists():
        join_driver(report, driver, data.get("pid"))
    presented = sum(bool(f["presented"]) for f in report["frames"])
    context = {"scope": "run_only", "frame_join": False}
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


def capture(candidate=None):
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
    with (root/"scroll.log").open("w") as log:
        proc = subprocess.Popen([probe, f"hacktion.trace.{os.getpid()}"], cwd=root, stderr=log, env=env)
        try:
            if not gate.wait_for(root/"ready", proc, 12):
                raise ValueError(f"startup failed, see {root}/scroll.log")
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
    parser.add_argument("--summary", action="store_true", help="stage distributions and evidence gaps")
    try:
        args = parser.parse_args()
        if args.candidate and not args.capture:
            parser.error("--candidate requires --capture")
        if args.deadline_seconds is not None or args.deadline_traces:
            result = (deadlines(*(p.read_text() for p in args.deadline_traces))
                      if args.deadline_traces else sample_deadlines(args.deadline_seconds))
            if args.summary:
                del result["frames"]
            print(json.dumps(result, allow_nan=False))
            sys.exit(0)
        root = capture(args.candidate) if args.capture else args.path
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
