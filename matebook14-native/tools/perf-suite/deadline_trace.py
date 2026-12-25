"""System-wide NMXAccel present/producer deadline ring parser and sampler."""
from collections import Counter, defaultdict
import math
from statistics import median
import subprocess
import time

SHARED = {"surface", "token", "enter_ns", "deadline_ns", "arm_ns", "live_ns", "cause"}
PRESENT = SHARED | {"ready_ns", "hw_frame", "phase_known", "phase_miss"}
PRODUCER = SHARED | {"marked_ns", "settled_ns", "worker_ready_ns"}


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
