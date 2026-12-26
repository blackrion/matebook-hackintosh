"""Offline W1.1 attribution. Kernel and GPUTIME windows are independent evidence."""
import argparse
import json
import math
from pathlib import Path
import re
import sys


TARGETS = {
    "commit_to_submit_us": "queue_submit_ahead",
    "copy_prep_us": "surface_copy_or_readback",
    "submit_to_fence_us": "gpu_render_pass_or_barriers",
    "fence_to_mark_us": "cpu_fence_to_mark_or_locks",
    "mark_to_finish_us": "cpu_finish_or_publication",
}
TOTAL = "commit_to_done_us"
COUNTERS = ("cb_count", "surface_cb_count", "multi_part_cbs", "total_parts",
            "max_parts_per_cb", "capture_wait_cbs", "ahead_parts", "worker_parts",
            "skipped_empty_parts", "metal_trace_parts")
KINDS = ("metal_explicit", "folded_surface_out", "folded_p4", "uma_snapshot", "buffer_sync_in")


def windows(text):
    if text.lstrip().startswith("{"):
        try:
            yield json.loads(text)
        except json.JSONDecodeError:
            for line in text.splitlines():
                if line.strip():
                    yield json.loads(line)
        return
    for line in text.splitlines():
        if "PRODTIME" not in line:
            continue
        row = line.split("PRODTIME", 1)[1].lstrip(": ")
        if row.startswith("{"):
            yield json.loads(row)
            continue
        fields = {k: float(v) for k, v in re.findall(r"(\w+)=(-?\d+(?:\.\d+)?)", row)}
        if "commit_to_done_ns" in fields or TOTAL in fields:
            yield fields


def totals(row):
    stages = row.get("stages", row)
    result = {}
    for name, value in stages.items():
        if name.endswith("_ns"):
            name = name[:-3] + "_us"
            value = float(value) / 1000
        if not name.endswith("_us") or name == "mean_us":
            continue
        if isinstance(value, dict):
            if "sum_ns" in value:
                value = value["sum_ns"] / 1000
            else:
                value = value["mean"] * value.get("count", row.get("cb_count", 1))
        if not math.isfinite(value) or value < 0:
            raise ValueError(f"invalid duration {name}")
        result[name] = value
    if "queue_wait_us" in result:
        result.setdefault("commit_to_submit_us", result.pop("queue_wait_us"))
    if not result.get(TOTAL):
        raise ValueError("missing positive commit_to_done_us")
    return result


def kernel_trace(text):
    header, times = [], []
    for line in text.splitlines():
        cols = line.split("debug.nmxaccel_producer_trace:", 1)[-1].split()
        if "enter_ns" in cols and "settled_ns" in cols:
            header = cols
        elif header and len(cols) == len(header):
            row = dict(zip(header, cols))
            try:
                enter, settled = int(row["enter_ns"]), int(row["settled_ns"])
            except ValueError:
                continue
            if 0 < enter <= settled:
                times.append((settled-enter)/1000)
    times.sort()
    if not times:
        return {"count": 0}
    return {"count": len(times), "mean": sum(times)/len(times), "max": times[-1],
            **{f"p{p}": times[math.ceil(len(times)*p/100)-1] for p in (50, 95, 99)}}


def analyze(text, jobtime="", producer_trace=""):
    busy = [float(x) for x in re.findall(r"GPUTIME[^\n]*?GPU busy in this process ([\d.]+)%", text)]
    kinds = []
    for unit, body in re.findall(r"GPUTIME\s+by kind([^:\n]*):([^\n]*)", text):
        values = re.findall(r"(render passes|compute|transfers|barrier-only|empty) ([\d.]+) ms", body)
        kinds.append({"unit": unit.strip(), "ms": {k: float(v) for k, v in values}})
    report = {"recommended_step4_target": None, "gputime_busy_pct": busy,
              "gputime_by_kind": kinds, "unaccounted_pct": None, "coverage_ok": False}
    if jobtime:
        report["jobtime_us"] = {
            k: {"mean": float(avg), "max": float(mx)}
            for k, avg, mx in re.findall(r"(\S+) ([\d.]+) \(([\d.]+)\)", jobtime)}
        report["jobtime_cpu_uncertain"] = "fw_hold is 0" in jobtime
    if producer_trace:
        report["enter_to_settled_us"] = kernel_trace(producer_trace)
    sums, counts, copies = {}, {}, {}
    count, overlaps = 0, 0
    for row in windows(text):
        count += 1
        durations = totals(row)
        if sum(durations.get(k, 0) for k in TARGETS) > durations[TOTAL] * (1+1e-10):
            overlaps += 1
        for k, v in durations.items():
            sums[k] = sums.get(k, 0) + v
        for k in COUNTERS:
            if k in row:
                old, new = counts.get(k, 0), int(row[k])
                counts[k] = max(old, new) if k == "max_parts_per_cb" else old + new
        for kind in KINDS:
            data = row.get("copy_kind", {}).get(kind)
            if data is None and kind in row:
                data = {"count": row[kind], "copy_bytes": row.get(kind+"_bytes", 0)}
            if data is not None:
                dst = copies.setdefault(kind, {"count": 0, "copy_bytes": 0})
                for k in dst:
                    dst[k] += int(data[k])
    report["windows"] = count
    if not count:
        report["reason"] = "no PRODTIME wall-clock denominator"
        return report
    pct = {k: 100*v/sums[TOTAL] for k, v in sums.items()}
    # Ignore nested GPU, capture cohort, lock, and first/last submit observations.
    unknown = 100*(sums[TOTAL]-sum(sums.get(k, 0) for k in TARGETS))/sums[TOTAL]
    if count == 1 and "stages" in row:
        report["stages"] = row["stages"]
    ok = not overlaps and -1e-8 <= unknown < 5
    report.update(counts, stages_pct=pct, totals_us=sums, copy_kind=copies,
                  unaccounted_pct=unknown, coverage_ok=ok, overlapping_windows=overlaps,
                  metal_bytes_available=False)
    candidates = {v: pct[k] for k, v in TARGETS.items() if pct.get(k, 0) > 25}
    # A capture hit by itself says nothing about how long the client waited.
    if pct.get("capture_wait_us", 0) > 25:
        candidates["capture_sync_wait"] = pct["capture_wait_us"]
    if ok and candidates:
        report["recommended_step4_target"] = max(candidates, key=candidates.get)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", nargs="?", type=Path, help="snapshot or log, default stdin")
    parser.add_argument("--jobtime", "--jobtime-stats", type=Path)
    parser.add_argument("--producer-trace", type=Path)
    args = parser.parse_args()
    try:
        report = analyze(args.input.read_text() if args.input else sys.stdin.read(),
                         args.jobtime.read_text() if args.jobtime else "",
                         args.producer_trace.read_text() if args.producer_trace else "")
        print(json.dumps(report, indent=2, allow_nan=False))
    except (ValueError, OSError, KeyError, TypeError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
