# SPDX-License-Identifier: MIT
"""Check the Gen5 ISA set without retaining any system binaries or scan logs."""
import hashlib
from pathlib import Path
import sys

from check_mps import category, census


def check(log, retry=None):
    rows, exports = census(log)
    _, digest, *ranges = Path(__file__).with_name("mps_gen5.txt").read_text().splitlines()
    names = "\n".join(row[0] for row in rows)
    if hashlib.sha256(names.encode()).hexdigest() != digest:
        sys.exit("Unexpected kernel order or names for 25G342")
    if not all(ok for _, ok in exports) or any("compiler signal" in row[4] for row in rows):
        sys.exit("MPS export or compiler failure")
    expected = []
    for token in " ".join(ranges).split():
        bounds = list(map(int, token.split("-")))
        expected.extend(range(bounds[0], bounds[-1]+1))
    if len(expected) != 2865 or sorted(set(expected)) != expected or not 1 <= expected[0] <= expected[-1] <= len(rows):
        sys.exit("Invalid Gen5 manifest")
    expired = []
    for i in expected:
        row = rows[i-1]
        if category(row) == "timeout":
            expired.append(i)
        elif not row[3]:
            sys.exit(f"ISA regression at {i}: {row}")
    if expired and not retry:
        sys.exit("NM_MPS_RETRY=," + ",".join(map(str, expired)) + ",")
    if retry:
        retried, _ = census(retry, partial=True)
        if len(retried) != len(expired):
            sys.exit(f"Expected {len(expired)} retries, got {len(retried)}")
        for i, row in zip(expired, retried):
            if row[0] != rows[i-1][0] or not row[3]:
                sys.exit(f"Failed retry at {i}: {row}")
    print(f"Gen5 verified {len(expected)} ISA entries including {len(expired)} retries")


if __name__ == "__main__":
    check(*sys.argv[1:])
