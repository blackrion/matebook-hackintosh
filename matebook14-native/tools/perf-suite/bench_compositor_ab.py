#!/usr/bin/env python3
"""120 Hz scroll / native drag comparison with read-only system rings.

Only the children receive the plugin and PRODTIME environment. The drag probe
moves a visual-effect window from CADisplayLink. Its intervals measure callback
cadence, not Metal presentation. Neither probe injects into WindowServer.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
import json
import math
import os
import re
from pathlib import Path
import signal
from statistics import median
import subprocess
import sys
import tempfile
import time

import deadline_trace
import frame_timeline
import probe_manifest
import producer_breakdown
from bench_metal_first_frame import cold_env, sha256
from hacktion_lib.counters import _COUNTER_SYSCTL_KEYS, diff_counters, parse_counters
from hacktion_lib.paths import ROOT, TOOLS, _guard_output_path
from hacktion_lib.status import _loaded_kexts_fast, _sysctl_batch

INSTALLED = Path("/Library/GPUBundles/NVMTLDriver.bundle")
SEED = INSTALLED.parent / "nvmtl/seed.spvpack"
BOOST = "debug.intelxe.disp_boost_stats"
PRESENT = "debug.nmxaccel_present_trace"
PRODUCER = "debug.nmxaccel_producer_trace"
KEYS = (*_COUNTER_SYSCTL_KEYS, BOOST, "debug.intelxe.sensors", "debug.intelxe.jobtime_stats",
        "debug.intelxefb_pacing", "debug.intelxefb_frame_trace_summary", "debug.intelxefb_tile4_stats",
        "debug.nmxaccel_retire_stats", "debug.nmxaccel_vbl_boost_fail", PRESENT, PRODUCER)
BOOST_COUNTERS = ("misses", "held", "effective", "ineffective", "partial", "inconclusive", "a_grants",
                  "a_renewals", "a_expiries", "a_boosted_ms", "hold_total_ms", "tops", "stepups",
                  "stepdowns", "burst_escapes", "quiet_resets", "miss_drops", "swap_starts", "swap_renewals")


def percentiles(data):
    values = sorted(data)
    if not values:
        return {"n": 0}
    return {"n": len(values), "p50": median(values), "p95": values[math.ceil(.95*len(values))-1],
            "p99": values[math.ceil(.99*len(values))-1], "max": values[-1]}


def screen_locked():
    # Keep only the lock bit. Do not persist the session dictionary.
    try:
        raw = subprocess.check_output(["ioreg", "-n", "Root", "-d1", "-l"], text=True, timeout=5)
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.search(r'"CGSSessionScreenIsLocked"\s*=\s*(Yes|No)', raw)
    return match[1] == "Yes" if match else None


def activity():
    # Keep only CPU accounting for the two named processes, never command arguments.
    rows = subprocess.check_output(["ps", "-Aww", "-o", "pid=,time=,comm="], text=True, timeout=5)
    out, compilers = {}, 0
    for line in rows.splitlines():
        fields = line.split(None, 2)
        if len(fields) != 3:
            continue
        pid, cpu, command = fields
        name = Path(command).name
        if name in ("clang", "clang++", "ninja", "rustc"):
            compilers += 1
        if name not in ("WindowServer", "WallpaperAerialsExtension"):
            continue
        seconds = 0.0
        for value in cpu.split(":"):
            seconds = seconds * 60 + float(value)
        out[f"{name}/{pid}"] = seconds
    return out, compilers


def snapshot(dest, i):
    sc = _sysctl_batch(KEYS)
    cpu, compilers = activity()
    row = dict(sysctls=sc, monotonic=time.monotonic(), cpu_seconds=cpu, build_processes=compilers,
               screen_locked=screen_locked())
    (dest / f"sample-{i}.json").write_text(json.dumps(row))
    return row


def boost(sc):
    parts = sc.get(BOOST, "").split()
    return {k: int(v) for k, v in zip(parts[::2], parts[1::2]) if v.isdecimal()}


def ring_stats(samples):
    """Join on token + timestamps inside each system ring interval, never by client time."""
    frames, rejected = [], Counter()
    cutoff, wrapped = None, 0
    for sample in samples:
        sc = sample["sysctls"]
        raw = sc.get(PRESENT, "")
        rows = deadline_trace.trace_table(raw, deadline_trace.PRESENT)
        latest = max((r["live_ns"] for r in rows), default=0)
        if cutoff is not None:
            if latest < cutoff:
                raise ValueError("present ring reset")
            if cutoff and all(r["live_ns"] != cutoff for r in rows):
                wrapped += 1
            report = deadline_trace.deadlines(raw, sc.get(PRODUCER, ""), cutoff)
            rejected.update(report["rejected"])
            pairs = {r["token"]: r for r in rows}
            for f in report["frames"]:
                r = pairs[f["token"]]
                f["stages_us"]["enter_to_ready"] = (r["ready_ns"]-r["enter_ns"])/1000
                frames.append(f)
        cutoff = latest
    return dict(joined=len(frames), rejected=dict(rejected), overwritten_windows=wrapped,
                phase_known=sum(f["phase_miss"] is not None for f in frames),
                phase_misses=sum(f["phase_miss"] is True for f in frames),
                categories=dict(Counter(f["category"] for f in frames)),
                all_us=deadline_trace.deadline_stats(frames),
                misses_us=deadline_trace.deadline_stats([f for f in frames if f["phase_miss"]]))


def system_stats(samples):
    if len(samples) < 2 or samples[-1]["monotonic"] <= samples[0]["monotonic"]:
        raise ValueError("empty capture interval")
    before, after = samples[0], samples[-1]
    a, b = before["sysctls"], after["sysctls"]
    if not a.get("kern.bootsessionuuid") or a["kern.bootsessionuuid"] != b.get("kern.bootsessionuuid"):
        raise ValueError("cannot compare counters across unknown or different boots")
    delta = diff_counters(parse_counters(a), parse_counters(b))
    # A due and the matching miss can straddle a sample boundary. Preserve
    # both counts, suppress impossible percentages and use joined rows above.
    timing = delta["display_120hz"]
    invalid = [k for k, v in timing.items() if k.endswith("_pct") and v is not None and not 0 <= v <= 100]
    for key in invalid:
        timing[key] = None
    initial, final = boost(a), boost(b)
    changes = {k: final[k]-initial[k] if k in initial and k in final and final[k] >= initial[k] else None
               for k in BOOST_COUNTERS}
    elapsed = after["monotonic"]-before["monotonic"]
    cpu = {k: round(100*(v-before["cpu_seconds"][k])/elapsed, 2) for k, v in after["cpu_seconds"].items()
           if k in before["cpu_seconds"] and v >= before["cpu_seconds"][k]}
    try:
        rings = ring_stats(samples)
    except (KeyError, ValueError) as e:
        rings = {"unverified": str(e)}
    # This is the last rolling window, not a subtraction of percentiles.
    mark = re.search(r"\bmark n (\d+) p50 (\d+) p95 (\d+) p99 (\d+) max (\d+)",
                     b.get("debug.nmxaccel_present_window", ""))
    mark_us = dict(zip(("n", "p50", "p95", "p99", "max"), map(int, mark.groups()))) if mark else None
    return dict(seconds=elapsed, process_cpu_pct=cpu, rolling_mark_us=mark_us, build_processes=[s["build_processes"] for s in samples],
                screen_locked=[s["screen_locked"] for s in samples],
                counters=delta, counter_window_skew=invalid, deadlines=rings,
                boost_delta=changes, boost_samples=[boost(s["sysctls"]) for s in samples])


def surface_stats(timeline, log):
    """Only join within one client PID. Unknown or reused SIDs stay unclassified."""
    paths = defaultdict(list)
    for sid, reason in re.findall(r"item 7: surface (\d+) .*? -> (the family's VRAM|a private image)", log):
        paths[int(sid)].append("shared" if reason.startswith("the family") else "private_copy")
    failures = {int(sid) for sid in re.findall(r"UMA surface (\d+) flags \w+ failed [^\n]+ errno 28\b", log)}
    groups = defaultdict(list)
    for r in timeline:
        sid = r.get("iosurface_id")
        matches = paths.get(sid, [])
        group = matches[0] if sid and len(matches) == 1 else "unknown"
        groups[group].append(r)
    return {k: dict(frames=len(rows),
                    enospc_frames=sum(r.get("iosurface_id") in failures for r in rows),
                    gpu_ms=percentiles((r["gpu_end"]-r["gpu_start"])*1000 for r in rows
                                       if r.get("completed") and r.get("gpu_start") and r.get("gpu_end")
                                       and 0 < r["gpu_start"] <= r["gpu_end"]))
            for k, rows in groups.items()}


def client_stats(work, data):
    if work == "drag":
        if not data.get("interval_ms"):
            raise ValueError("drag has no callback intervals")
        return dict(endpoint=data["clock"], interval_ms=percentiles(data["interval_ms"]),
                    avg_fps=data["metrics"]["avg_fps"])
    report = frame_timeline.replay(data)
    frames = report["frames"]
    intervals = [r["interval_ms"] for r in frames if r["interval_ms"] and r["previous_index"] is not None]
    # Zero presentedTime is a discarded drawable. Keep render throughput
    # available under occlusion, without promoting completion to presentation.
    commits, gpu_ends, latency = [], [], []
    previous = {}
    for row in data["timeline"]:
        last = previous.get(row["round"])
        if last and row["index"] == last["index"]+1:
            commits.append(1000*(row["commit"]-last["commit"]))
            if row.get("completed") and last.get("completed") and row.get("gpu_end") and last.get("gpu_end"):
                dt = row["gpu_end"] - last["gpu_end"]
                if dt > 0:
                    gpu_ends.append(1000*dt)
        if row.get("completed") and row.get("gpu_end") and row["gpu_end"] >= row["commit"]:
            latency.append(1000*(row["gpu_end"]-row["commit"]))
        previous[row["round"]] = row
    stages = {name: percentiles(f["stages_ms"][name] for f in frames if name in f["stages_ms"])
              for name in ("wake_late", "next_drawable", "encode_and_prepare", "commit_call", "gpu",
                           "gpu_end_to_presented", "target_to_presented")}
    return dict(endpoint=report["endpoint"], interval_ms=percentiles(intervals),
                presentation="observed" if intervals else "unverified",
                commit_interval_ms=percentiles(commits), gpu_end_interval_ms=percentiles(gpu_ends),
                commit_to_gpu_end_ms=percentiles(latency),
                gpu_completed=sum(row.get("completed") is True for row in data["timeline"]),
                submitted=report["submitted"], shown=sum(bool(r["presented"]) for r in frames),
                discarded=sum("discarded" in r["issues"] for r in frames),
                over_12_5_ms=sum(t > 12.5 for t in intervals) if intervals else None, stages_ms=stages,
                startup_ms=report["main_to_first_presented_ms"], issues=report["issues"],
                uncertain_frames=report["uncertain_frames"])


def measure(root, name, work, plugin=None, duration=0, quick=False):
    dest = root / name
    dest.mkdir()
    print(dest, file=sys.stderr, flush=True)
    if work == "idle":
        samples = [snapshot(dest, 0)]
        end = time.monotonic() + duration
        while (left := end - time.monotonic()) > 0:
            time.sleep(min(4, left))
            samples.append(snapshot(dest, len(samples)))
        return {"name": name, "system": system_stats(samples)}

    env = cold_env(dest, SEED if SEED.is_file() else None, os.environ)
    env["NVMTL_PRODTIME"] = "1"
    cmd = [ROOT / "hacktion", "run", "--plugin", plugin, "--interpose-dir", root, "--"]
    if work == "scroll":
        # The native probe verifies class_getImageName and exits on fallback.
        env["NVMTL_PROBE_BUNDLE"] = str(plugin)
        cmd.extend([root / "scroll_burst_120hz", f"hacktion.scroll.{os.getpid()}.{name}"])
    else:
        cmd.append(root / "native_window_drag")
        if quick:
            cmd.append("--quick")
    with (dest / "stdout").open("w") as out, (dest / "stderr").open("w") as err:
        with subprocess.Popen(cmd, cwd=dest, env=env, stdout=out, stderr=err, start_new_session=True) as proc:
            try:
                started = time.monotonic()
                if work == "scroll":
                    while not (dest / "ready").exists():
                        if proc.poll() is not None or time.monotonic() - started > 25:
                            raise RuntimeError(f"no scroll handshake, see {dest}/stderr")
                        time.sleep(.02)
                samples = [snapshot(dest, 0)]
                if work == "scroll":
                    (dest / "go").touch()
                while proc.poll() is None:
                    try:
                        proc.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        if time.monotonic() - started > 65:
                            raise RuntimeError(f"timeout, see {dest}/stderr")
                    samples.append(snapshot(dest, len(samples)))
                if proc.returncode:
                    raise RuntimeError(f"{name} exited {proc.returncode}, see {dest}/stderr")
            finally:
                if proc.poll() is None:
                    os.killpg(proc.pid, signal.SIGKILL)
    data = json.loads((dest / ("frames.json" if work == "scroll" else "stdout")).read_text())
    stderr = (dest / "stderr").read_text(errors="replace")
    image = str(plugin / "Contents/MacOS/NVMTLDriver")
    loaded = (f"Metal device image {image}" in stderr.splitlines() if work == "scroll" else
              any(line.startswith("interpose: device ") and "(none)" not in line and
                  line.endswith(f" from {plugin}") for line in stderr.splitlines()))
    log = dest / "driver.log"
    text = log.read_text(errors="replace") if log.exists() else ""
    if work == "scroll":
        text = "\n".join(line for line in text.splitlines() if line.startswith(f"pid {data['pid']} NVMTL:"))
    pt = producer_breakdown.analyze(text)
    if not loaded or (work == "scroll" and not pt["windows"]):
        raise RuntimeError(f"missing driver identity or PRODTIME, see {dest}")
    client = client_stats(work, data)
    if work == "scroll":
        client["surface_paths"] = surface_stats(data["timeline"], text)
    return dict(name=name, workload=work, plugin=str(plugin), driver_verified=loaded,
                client=client, prodtime=pt, system=system_stats(samples))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--installed", type=Path, default=INSTALLED)
    p.add_argument("--candidate", type=Path, required=True)
    p.add_argument("--output-dir", type=Path, required=True, help="parent for a private capture directory")
    p.add_argument("--pairs", type=int, default=2, help="repeat A/B pairs with alternating order")
    p.add_argument("--quick", action="store_true", help="3 s native drag instead of 30 s")
    args = p.parse_args()
    try:
        if args.pairs < 1:
            raise ValueError("expected at least one pair")
        drivers = {"installed": args.installed.resolve(strict=True), "candidate": args.candidate.resolve(strict=True)}
        identities = {k: sha256(v / "Contents/MacOS/NVMTLDriver") for k, v in drivers.items()}
        parent = _guard_output_path(args.output_dir, "capture directory", forbid_active_repos=True)
        parent.mkdir(parents=True, exist_ok=True)
        root = Path(tempfile.mkdtemp(prefix="pacing-", dir=parent))
        for key in ("startup", "drag"):
            src = TOOLS / probe_manifest.source_path(key)
            subprocess.run(probe_manifest.compile_command(src, root / src.stem), check=True)
        rows = []
        result = dict(schema=1, captured_utc=datetime.now(timezone.utc).isoformat(), root=str(root),
                      loaded_kexts=_loaded_kexts_fast(), driver_sha256=identities,
                      seed=str(SEED) if SEED.is_file() else None, samples=rows)
        for i in range(args.pairs):
            rows.append(measure(root, f"idle-{i}", "idle", duration=8 if args.quick else 32))
            order = list(drivers) if i % 2 == 0 else list(reversed(drivers))
            for work in ("scroll", "drag"):
                for label in order:
                    row = measure(root, f"{work}-{i}-{label}", work, drivers[label], quick=args.quick)
                    rows.append(dict(row, arm=label))
        print(json.dumps(result, indent=2, allow_nan=False))
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as exc:
        p.error(str(exc))


if __name__ == "__main__":
    main()
