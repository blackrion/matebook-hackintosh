# SPDX-License-Identifier: MIT
"""Verify the ordered Gen7 ISA manifest against full and serial scan logs."""
import hashlib
import sys

from check_mps import category, census, distribution
from check_mps_gen6 import manifest


def check(log, retry=None):
    rows, exports = census(log)
    digest = hashlib.sha256("\n".join(r[0] for r in rows).encode()).hexdigest()
    previous = manifest(6, digest, len(rows))
    current = manifest(7, digest, len(rows))
    if len(previous) != 2879 or not previous <= current or len(current) != 3110:
        sys.exit("Lost Gen6 entries or incomplete Gen7 manifest")
    print(distribution(rows))
    if not all(ok for _, ok in exports) or not all(row[1] for row in rows):
        sys.exit("AIR decode regression")
    if any("compiler signal" in row[4] for row in rows):
        sys.exit("Compiler signal failure")
    if sum(category(row) in ("A", "B") for row in rows) > 11:
        sys.exit("Gen7 non-timeout failure budget exceeded")
    pending = sorted(i for i in current if not rows[i-1][3])
    for i in pending:
        if category(rows[i-1]) != "timeout":
            sys.exit(f"ISA regression at {i}: {rows[i-1]}")
    if pending and not retry:
        sys.exit("NM_MPS_RETRY=," + ",".join(map(str, pending)) + ",")
    if retry:
        retried, _ = census(retry, partial=True)
        if len(retried) != len(pending):
            sys.exit(f"Expected {len(pending)} retries, got {len(retried)}")
        for i, row in zip(pending, retried):
            if row[0] != rows[i-1][0] or not row[3]:
                sys.exit(f"Failed retry at {i}: {row}")
    print(f"Gen7 verified {len(current)} ISA entries including {len(pending)} retries")
    print(f"Gen6 verified {len(previous)} ISA entries including {len(previous.intersection(pending))} retries")


if __name__ == "__main__":
    check(*sys.argv[1:])
