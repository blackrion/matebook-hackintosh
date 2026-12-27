# SPDX-License-Identifier: MIT
"""Unprivileged subset of hacktion counters for the Metal hardware gate."""
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "matebook14-native/tools"))
from hacktion_lib import counters

keys = ("debug.intelxe.stats", "debug.intelxe.waitlat_stats", "kern.boottime")
raw = subprocess.check_output(["sysctl", *keys], text=True)
values = counters.parse_sysctl_batch_output(raw, keys)
data = counters.parse_counters(values)
data["diagnostics"] = counters.collect_diagnostics(counters.parse_boottime_epoch(values["kern.boottime"]))
gpu = data["gpu_sync"]
diag = data["diagnostics"]
boot, day = diag["since_boot"], diag["last_24h"]
if not values.get("kern.boottime") or not diag["directories_scanned"]:
    sys.exit("Missing diagnostic report baseline")
print(f"stall:{boot['shutdown_stall']}/{day['shutdown_stall']} "
      f"hang:{boot['hang_spin']}/{day['hang_spin']} "
      f"missed_irq={gpu['missed_irq']} dispatch_faults={gpu['dispatch_faults']}")
