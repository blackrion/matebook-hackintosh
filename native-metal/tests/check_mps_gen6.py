# SPDX-License-Identifier: MIT
"""Validate the Gen6 budget and the complete per-ordinal ISA manifest."""
import hashlib
from pathlib import Path
import sys

from check_mps import category, census, distribution


def manifest(generation, digest, count):
    path = Path(__file__).with_name(f"mps_gen{generation}.txt")
    _, expected, *lines = path.read_text().splitlines()
    if expected != digest:
        sys.exit(f"Gen{generation} kernel order or name mismatch")
    entries = []
    for token in " ".join(lines).split():
        lo, sep, hi = token.partition("-")
        start, end = int(lo), int(hi if sep else lo)
        if not 1 <= start <= end <= count or (entries and start <= entries[-1]):
            sys.exit(f"Invalid interval in {path.name}: {token}")
        entries.extend(range(start, end + 1))
    return set(entries)


def check(log, retry=None):
    rows, exports = census(log)
    names = "\n".join(row[0] for row in rows)
    digest = hashlib.sha256(names.encode()).hexdigest()
    previous = manifest(5, digest, len(rows))
    current = manifest(6, digest, len(rows))
    if len(previous) != 2865 or len(current) != 2879 or not previous <= current:
        sys.exit("Invalid Gen6 manifest size or lost Gen5 entries")
    print(distribution(rows))
    if sum(category(r) in ("A", "B") for r in rows) >= 50:
        sys.exit("Gen6 non-timeout failure budget exceeded")
    if not all(ok for _, ok in exports) or any("compiler signal" in r[4] for r in rows):
        sys.exit("Export decode or compiler signal failure")
    missing = sorted(i for i in current if not rows[i-1][3])
    for i in missing:
        if category(rows[i-1]) != "timeout":
            sys.exit(f"ISA regression at {i}: {rows[i-1]}")
    if missing and not retry:
        sys.exit("NM_MPS_RETRY=," + ",".join(map(str, missing)) + ",")
    if retry:
        retried, _ = census(retry, partial=True)
        if len(retried) != len(missing):
            sys.exit(f"Expected {len(missing)} retries, got {len(retried)}")
        for i, row in zip(missing, retried):
            if row[0] != rows[i-1][0] or not row[3]:
                sys.exit(f"Failed retry at {i}: {row}")
    print(f"Gen6 verified {len(current)} ISA entries including {len(missing)} retries")


if __name__ == "__main__":
    check(*sys.argv[1:])
