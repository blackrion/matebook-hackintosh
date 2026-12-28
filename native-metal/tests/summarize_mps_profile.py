# SPDX-License-Identifier: MIT
"""Exclusive CPU time including interrupted stages, plus nested NIR pass samples."""
from collections import Counter
from pathlib import Path
import sys

from check_mps import category, census


def summarize(log, trace, subset=False):
    rows, _ = census(log, partial=subset)
    if subset:
        indices = [int(line.split()[-1]) for line in Path(log).read_text().splitlines()
                   if line.startswith("retry ordinal ")]
        if not indices or indices != sorted(set(indices)) or len(indices) != len(rows):
            sys.exit("Expected ordered subset log with retry ordinals")
        pending = set(indices)
        results = dict(zip(indices, rows))
        print("ordinal  result    last      lower     pre    opts   total (CPU s)")
    else:
        pending = {i for i, row in enumerate(rows, 1) if category(row) == "timeout"}
    per_entry = {}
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
                per_entry[index] = Counter()
            continue
        if pid not in active or event.startswith("scratch:"):
            continue
        index, last, stack = active[pid]
        if event.startswith("pass:"):
            passes[event[5:]] += now
            continue
        elapsed = max(0, now-last)
        stages[stack[-1]] += elapsed
        per_entry[index][stack[-1]] += elapsed
        if event == "end":
            stops[stack[-1]] += 1
            if subset:
                sample = per_entry[index]
                print(f"{index:7}  {category(results[index]):9} {stack[-1]:8} "
                      f"{sample['lower']/1e6:6.3f} {sample['pre']/1e6:7.3f} "
                      f"{sample['opts']/1e6:7.3f} {sum(sample.values())/1e6:7.3f}")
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
    if len(sys.argv) == 4 and sys.argv[1] == "--subset":
        summarize(*sys.argv[2:], subset=True)
    else:
        summarize(*sys.argv[1:])
