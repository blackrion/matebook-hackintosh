# SPDX-License-Identifier: MIT
"""Run hacktion counters with only unprivileged telemetry sources."""
import contextlib
import io
import re
import runpy
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "matebook14-native/tools"))
from hacktion_lib import counters

offline = sys.argv[1:] == ["--offline"]
quick = counters._run_quick


def unprivileged(command, **kwargs):
    if command[0] not in ("sysctl", "pmset"):
        return ""
    return quick(command, **kwargs)


counters._run_quick = unprivileged
sys.argv = ["hacktion", "counters"]
output = io.StringIO()
with contextlib.redirect_stdout(output):
    try:
        runpy.run_path(str(root / "hacktion"), run_name="__main__")
    except SystemExit as exc:
        if exc.code:
            raise
snapshot = output.getvalue()
print(snapshot, end="")
for name in ("dispatch_faults", "missed_irq", "hang", "stall"):
    if not re.search(r"\b" + name + r"[:=](0x[\da-fA-F]+|\d+(?:/\d+)?)\b", snapshot):
        if not offline:
            sys.exit(f"Missing unprivileged counter {name}")
        print(f"Offline only: missing {name}, live gate unavailable", file=sys.stderr)
