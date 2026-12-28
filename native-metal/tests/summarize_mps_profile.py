# SPDX-License-Identifier: MIT
"""Exclusive CPU time including interrupted stages, plus nested NIR pass samples."""
from collections import Counter
from pathlib import Path
import sys

from check_mps import category, census


def summarize(log, trace):
    rows, _ = census(log)
    pending = {i for i, row in enumerate(rows, 1) if category(row) == "timeout"}
    active = {}
    stages, passes, stops = Counter(), Counter(), Counter()
    for line in Path(trace).read_text().splitlines():
        fields = line.split()
        if len(fields) != 3 or not all(v.isdecimal() for v in fields[:2]):
            continue
        pid, ticks, event = fields
        now = int(ticks)
        if event.startswith("entry:"):
            index = int(event[6:])
            if index in pending:
                active[pid] = (index, now, ["other"])
            continue
        if pid not in active or event.startswith("scratch:"):
            continue
        index, last, stack = active[pid]
        if event.startswith("pass:"):
            passes[event[5:]] += now
            continue
        stages[stack[-1]] += max(0, now-last)
        if event == "end":
            stops[stack[-1]] += 1
            pending.remove(index)
            del active[pid]
            continue
        if event.startswith("/"):
            if stack.pop() != event[1:]:
                sys.exit(f"Unbalanced event {event} at {index}")
        else:
            stack.append(event)
        active[pid] = index, now, stack
    if pending:
        sys.exit(f"Missing CPU samples for {sorted(pending)}")
    print("Last observed stages", stops)
    total = sum(stages.values())
    for stage, time in stages.most_common():
        print(f"{stage:16} {time/1e6:8.3f}s {100*time/total:5.2f}%")
    print("Nested pass samples >= 100 us")
    for name, time in passes.most_common(15):
        print(f"{name:40} {time/1e6:8.3f}s")


if __name__ == "__main__":
    summarize(*sys.argv[1:])
