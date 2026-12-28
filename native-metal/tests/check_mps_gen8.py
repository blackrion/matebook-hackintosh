# SPDX-License-Identifier: MIT
"""Verify the entire Gen7 set and new Gen8 ISA entries in ordered scans."""
import hashlib
import sys

from check_mps import category, census, distribution
from check_mps_gen6 import manifest


def check(log, retry=None):
    rows, exports = census(log)
    digest = hashlib.sha256("\n".join(r[0] for r in rows).encode()).hexdigest()
    previous = manifest(7, digest, len(rows))
    current = manifest(8, digest, len(rows))
    if len(previous) != 3110 or len(current) != 3215 or not previous <= current:
        sys.exit("Lost Gen7 entries or incomplete Gen8 manifest")
    print(distribution(rows))
    if not all(ok for _, ok in exports) or not all(row[1] for row in rows):
        sys.exit("AIR decode regression")
    if any("compiler signal" in row[4] for row in rows):
        sys.exit("Compiler signal failure")
    if sum(category(row) in ("A", "B") for row in rows) > 11:
        sys.exit("Gen8 non-timeout failure budget exceeded")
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
    print(f"Gen7 verified {len(previous)} ISA entries including {len(previous.intersection(pending))} retries")
    print(f"Gen8 verified {len(current)} ISA entries including {len(pending)} retries")


if __name__ == "__main__":
    check(*sys.argv[1:])
