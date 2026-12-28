# SPDX-License-Identifier: MIT
"""Check every Gen9 first-scan timeout, including duplicate entry names."""
import hashlib
from pathlib import Path
import sys

from check_mps import category, census, distribution
from check_mps_gen6 import manifest


def verified(log, retry):
    rows, exports = census(log)
    digest = hashlib.sha256("\n".join(r[0] for r in rows).encode()).hexdigest()
    previous = manifest(8, digest, len(rows))
    if len(previous) != 3215 or not all(ok for _, ok in exports):
        sys.exit("Gen8 manifest or visible AIR regression")
    print("First scan", distribution(rows))
    if sum(category(r) in ("A", "B") for r in rows) > 11:
        sys.exit("Gen9 non-timeout failure budget exceeded")
    pending = [i for i, r in enumerate(rows, 1) if category(r) == "timeout"]
    if pending and retry is None:
        sys.exit("NM_MPS_RETRY=," + ",".join(map(str, pending)) + ",")
    retried = []
    if retry:
        retried, _ = census(retry, partial=True)
        ids = [int(line.split()[-1]) for line in Path(retry).read_text().splitlines()
               if line.startswith("retry ordinal ")]
        if ids != pending or len(retried) != len(pending):
            sys.exit("Expected exactly one ordered retry per timeout")
    print("Serial", distribution(retried))
    if any(not r[1] or "compiler signal" in r[4] for r in rows + retried):
        sys.exit("AIR decode or compiler signal failure")
    for i, row in zip(pending, retried):
        if row[0] != rows[i-1][0]:
            sys.exit(f"Wrong retry at {i}")
        rows[i-1] = row
    current = {i for i, r in enumerate(rows, 1) if r[3]}
    if previous - current:
        sys.exit(f"Lost Gen8 ISA ordinals {sorted(previous-current)}")
    print(f"Verified {len(current)}/{len(rows)} ({len(current)/len(rows):.2%}), "
          f"{len(current-previous)} new, 0 lost")
    return digest, current


def check(log, retry=None):
    digest, current = verified(log, retry)
    expected = manifest(9, digest, 3378)
    if len(expected) != 3244 or not manifest(8, digest, 3378) <= expected:
        sys.exit("Invalid Gen9 manifest")
    if expected - current:
        sys.exit(f"Lost Gen9 ISA ordinals {sorted(expected-current)}")


if __name__ == "__main__":
    check(*sys.argv[1:])
