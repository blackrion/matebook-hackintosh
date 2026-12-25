"""Measure isolated QoS placement and system-wide IntelHybridCores deltas."""

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
import probe_manifest as probes

CLASSES = ("ui", "background", "utility", "rt")
BUCKETS = ("p_primary", "idle_smt", "contended_smt", "e")


def snapshot():
    try:
        return subprocess.check_output(
            ["sysctl", "-n", "debug.hc_stat"], text=True, timeout=1,
            stderr=subprocess.DEVNULL,
        ).strip()
    except (OSError, subprocess.SubprocessError):
        return None


def counters(raw):
    if not isinstance(raw, str) or len(raw) > 4096 or not re.match(r"state 1\b", raw):
        return {}
    result = {}
    for part in raw.split("|"):
        part = part.strip()
        # 0.5.1 reports fg (not necessarily UI) and SMT totals separately.
        pair = re.fullmatch(r"(fg|bg|utility|ui|rt) (E/P|P/E) ([0-9]{1,20})/([0-9]{1,20})", part)
        if pair:
            row = {"bg": "background"}.get(pair[1], pair[1])
            for key, value in zip(pair[2].lower().split("/"), pair.groups()[2:]):
                if (row, key) in result:
                    return {}
                result[row, key] = int(value)
        smt = re.fullmatch(r"(?:(ui|bg|background|utility|rt) )?smt prim ([0-9]{1,20}) "
                           r"sec-free ([0-9]{1,20}) sec-cont ([0-9]{1,20})(?: E ([0-9]{1,20}))?", part)
        if smt:
            row = smt[1] or "aggregate"
            target = "background" if row == "bg" else row
            for key, value in zip(BUCKETS, smt.groups()[1:]):
                if value is not None:
                    if (target, key) in result:
                        return {}
                    result[target, key] = int(value)
    return result


def placement_delta(before, after):
    a, b = counters(before), counters(after)
    reset = any(b[k] < a[k] for k in a.keys() & b.keys())
    delta = {} if reset else {k: b[k] - a[k] for k in a.keys() & b.keys()}
    rows = {}
    for name in (*CLASSES, "fg", "aggregate"):
        row = {key: delta.get((name, key)) for key in (*BUCKETS, "p")}
        complete = all(row[k] is not None for k in BUCKETS)
        active = complete and sum(row[k] for k in BUCKETS) > 0
        rows[name] = dict(row, status="observed" if active else "unverified")
    complete = all(rows[k]["status"] == "observed" for k in CLASSES)
    reason = ("counter_reset" if reset else "missing" if not a or not b
              else "stale" if not any(delta.values()) else "incomplete_or_inactive")
    return dict(status="observed" if complete else "unverified",
                reason=None if complete else reason, delta=rows,
                before=before, after=after)


def _build_placement(tmp):
    src = TOOLS / probes.source_path("ipc")
    try:
        from hacktion_lib.probes import _cached_native_probe, default_probe_cache_dir
        rc, exe = _cached_native_probe(src, default_probe_cache_dir())
        if rc != 0:
            raise subprocess.CalledProcessError(rc, probes.compile_command(src, exe))
        return exe
    except ImportError:
        exe = Path(tmp) / probes.product(src)
        subprocess.run(probes.compile_command(src, exe), check=True)
        return exe


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="matebook14-native-qos-") as tmp:
        exe = _build_placement(tmp)
        before = snapshot()
        output = subprocess.check_output([exe, "200" if args.quick else "3000"])
        after = snapshot()
    data = json.loads(output)
    data["intel_hybrid_cores"] = placement_delta(before, after)
    times = sorted(data.pop("rtt_ns"))
    data["pipe_rtt_p99_us"] = times[(99 * len(times) + 99) // 100 - 1] / 1000
    data["ui_residency"] = data["ui_p"] / len(times)
    data["spill_penalty"] = 0.2 * data["bg_p"] / len(times)
    data["remove_hctput"] = (data["ui_residency"] - data["spill_penalty"] < 0.95
                             if data["intel_hybrid_cores"]["status"] == "observed" else None)
    print(json.dumps(data))


if __name__ == "__main__":
    main()
