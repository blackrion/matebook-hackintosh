#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One bounded, unprivileged wake-lateness sample on Intel macOS."""
from collections import Counter
import json
import math
from pathlib import Path
import subprocess
import tempfile
import time


def summarize(raw, expected=128):
    result = {}
    rows = {"interactive": [], "background": []}
    for line in raw.splitlines():
        qos, ns, kind, apic = line.split()
        if qos not in rows or int(ns) < 0 or not 0 <= int(apic) <= 255:
            raise ValueError("invalid sample")
        core = {0x40: "P", 0x20: "E"}.get(int(kind), "unknown")
        rows[qos].append((int(ns), core, apic))
    for qos, data in rows.items():
        if len(data) != expected:
            raise ValueError("incomplete sample")
        times = sorted(ns for ns, _, _ in data)
        p50, p95, p99 = (times[math.ceil(expected*p/100)-1] for p in (50, 95, 99))
        result[qos] = dict(n=expected, p50_us=p50/1000, p95_us=p95/1000,
                           p99_us=p99/1000, jitter_us=(p99-p50)/1000,
                           cores=Counter(core for _, core, _ in data),
                           apic=Counter(cpu for _, _, cpu in data))
    return result


def main():
    start = time.monotonic()

    def run(*args):
        return subprocess.check_output(args, text=True, timeout=1.85-(time.monotonic()-start))

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"placement"
        run("/usr/bin/clang", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
            Path(__file__).with_name("qos_placement.c"), "-o", exe)
        result = summarize(run(exe))
    print(json.dumps(dict(seconds=round(time.monotonic()-start, 3), **result), sort_keys=True))


if __name__ == "__main__":
    try:
        main()
    except subprocess.TimeoutExpired:
        raise SystemExit("QoS time budget exhausted, no usable sample")
