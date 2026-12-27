# SPDX-License-Identifier: MIT
"""Validate the 25G342 MPS scan and optionally compare a previous scan."""
from collections import Counter
from pathlib import Path
import re
import sys


def census(path):
    kernels, exports = [], []
    for line in Path(path).read_text().splitlines():
        match = re.fullmatch(r"CS (\S+)(?: \[imageblock\])? AIR=([01]) NIR=([01]) ISA=(\d+)B ?(.*)", line)
        if match:
            name, air, nir, size, error = match.groups()
            if int(size) and (nir != "1" or air != "1"):
                sys.exit(f"{name} produced ISA without validated AIR/NIR")
            reason = re.sub(r"^#\d+ (?:CALL subop=\d+ )?", "", error).split(" operands=")[0].strip()
            kernels.append((name, int(air), int(nir), int(size), reason))
        match = re.match(r"library (\S+) visible AIR=([01])", line)
        if match:
            exports.append((match[1], int(match[2])))
    if len(kernels) != 3378 or len(exports) != 4445:
        sys.exit(f"Incomplete MPS scan {len(kernels)} kernels, {len(exports)} exports")
    return kernels, exports


def check(path, baseline=None):
    kernels, exports = census(path)
    if baseline:
        previous, library = census(baseline)
        gains = Counter()
        for before, after in zip(previous, kernels):
            if before[0] != after[0] or any(a and not b for a, b in zip(before[1:4], after[1:4])):
                sys.exit(f"MPS regression or changed entry order {before} -> {after}")
            if after[3] and not before[3]:
                gains[before[4]] += 1
        for before, after in zip(library, exports):
            if before[0] != after[0] or before[1] > after[1]:
                sys.exit(f"MPS export regression or changed order {before} -> {after}")
        print("Retained all previous entries, ISA gains by first failure", gains.most_common(10))
    # BR subop is a basic-block number, not an opcode. Group visible
    # references by linkage contract rather than by each exported name.
    failures = Counter("MTL_VISIBLE_FN_REF" if ".MTL_VISIBLE_FN_REF" in reason else
                       reason.split(" subop=")[0]
                       for _, _, _, size, reason in kernels if not size)
    print("Remaining CS failures by category", failures.most_common(5))
    if any("compiler signal" in row[4] for row in kernels):
        sys.exit("MPS compiler terminated by signal")
    if not any(row[0] == "generate_keypoint_list" and row[3] for row in kernels):
        sys.exit("Missing generate_keypoint_list ISA")
    air, nir, isa = (sum(bool(row[i]) for row in kernels) for i in (1, 2, 3))
    if air < 2790 or min(nir, isa) < 2400 or sum(ok for _, ok in exports) < 4429:
        sys.exit(f"MPS coverage below minimum AIR={air} NIR={nir} ISA={isa}")


if __name__ == "__main__":
    check(*sys.argv[1:])
