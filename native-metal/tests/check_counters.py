# SPDX-License-Identifier: MIT
"""Check the boot counters around each submission, retaining sticky bits."""
import os
from pathlib import Path
import re
import subprocess
import sys


def diagnostics(text):
    values = {k: int(v) for k, v in re.findall(r'\b(stall|hang):(\d+)/\d+', text)}
    irq = re.search(r'\bmissed_irq=(\d+)\b', text)
    faults = re.search(r'\bdispatch_faults=(0x[0-9a-fA-F]+)\b', text)
    if len(values) != 2 or not irq or not faults:
        sys.exit("Incomplete counters")
    values.update(missed_irq=int(irq[1]), dispatch_faults=int(faults[1], 16))
    if values['dispatch_faults'] != int(os.getenv('NM_EXPECT_DISPATCH_FAULTS', '0'), 0):
        sys.exit(f"Unexpected dispatch_faults={faults[1]}")
    return values


def sample_counters():
    # Keep sysctl available while excluding /usr/bin/sudo from optional probes.
    return subprocess.check_output([sys.executable, './hacktion', 'counters'], text=True,
                                   env=dict(os.environ, PATH='/usr/sbin:/sbin:/bin'))


if __name__ == '__main__':
    if sys.argv[1:] == ['--sample']:
        print(sample_counters(), end='')
        sys.exit(0)
    before = diagnostics(Path(sys.argv[1]).read_text())
    if len(sys.argv) == 2:
        sample = sample_counters()
    else:
        sample = Path(sys.argv[2]).read_text()
    after = diagnostics(sample)
    delta = {k: after[k] - v for k, v in before.items()}
    print(f"counters {after} delta {delta}", flush=True)
    if any(delta.values()):
        sys.exit("GPU counters changed")
