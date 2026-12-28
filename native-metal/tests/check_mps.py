# SPDX-License-Identifier: MIT
"""Validate the 25G342 MPS scan and optionally compare a previous scan."""
from collections import Counter
from pathlib import Path
import re
import sys


def census(path, *, partial=False):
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
    if not partial and (len(kernels) != 3378 or len(exports) != 4445):
        sys.exit(f"Incomplete MPS scan {len(kernels)} kernels, {len(exports)} exports")
    return kernels, exports


def category(row):
    # Classify only the first observed blocker. A portable operation may hide
    # an AGX intrinsic further down the same control-flow graph.
    if row[3]:
        return "ISA"
    reason = row[4]
    if reason.startswith("timeout "):
        return "timeout"
    if re.search(r"^(?:llvm|air)\.agx[0-9]*\.", reason) or "cooperative_tensor" in reason or "imageblock" in reason:
        return "B"
    return "A"


def distribution(rows):
    counts = Counter(map(category, rows))
    return " ".join(f"{key}={counts[key]}" for key in ("A", "B", "timeout", "ISA"))


def check(path, baseline=None, retry=None):
    kernels, exports = census(path)
    print("Current first blockers", distribution(kernels))
    timeouts = Counter(row[4] for row in kernels if row[4].startswith("timeout "))
    print("Timeouts (excluded from ISA)", sum(timeouts.values()), dict(timeouts))
    if baseline:
        previous, library = census(baseline)
        print("Previous first blockers", distribution(previous))
        for group in ("A", "B"):
            print(f"Previous {group} now", distribution(
                new for old, new in zip(previous, kernels) if category(old) == group))
        gains = Counter()
        expired = []
        for index, (before, after) in enumerate(zip(previous, kernels), 1):
            if before[0] != after[0]:
                sys.exit(f"Changed entry order {before} -> {after}")
            if any(a and not b for a, b in zip(before[1:4], after[1:4])):
                if not after[4].startswith("timeout "):
                    sys.exit(f"MPS regression {before} -> {after}")
                if before[3]:
                    expired.append(index)
            if after[3] and not before[3]:
                gains[before[4]] += 1
        for before, after in zip(library, exports):
            if before[0] != after[0] or before[1] > after[1]:
                sys.exit(f"MPS export regression or changed order {before} -> {after}")
        print("Previously successful ISA now timed out", len(expired))
        if expired:
            print("NM_MPS_RETRY=," + ",".join(map(str, expired)) + ",")
        if retry:
            # Preserve full-scan numbers. Retry logs must contain exactly the
            # requested entries, in library order, including duplicate names.
            retried, _ = census(retry, partial=True)
            if len(retried) != len(expired):
                sys.exit(f"Expected {len(expired)} retries, got {len(retried)}")
            for index, row in zip(expired, retried):
                if row[0] != previous[index-1][0] or not row[3]:
                    sys.exit(f"Failed MPS retry at {index}: {row}")
            print(f"Original ISA revalidated {len(retried)}/{len(expired)} retries")
        print("New ISA by first failure", sum(gains.values()), gains.most_common(10))
    # BR subop is a basic-block number, not an opcode. Group visible
    # references by linkage contract rather than by each exported name.
    failures = Counter("MTL_VISIBLE_FN_REF" if ".MTL_VISIBLE_FN_REF" in reason else
                       reason.split(" subop=")[0]
                       for _, _, _, size, reason in kernels if not size and not reason.startswith("timeout "))
    print("Non-timeout CS failures", sum(failures.values()), failures.most_common(5))
    for name in ("onesweep_scatter", "onesweep_histogram", "mps_gather_qmm_rhs_t_float_16"):
        probe = next((row for row in kernels if row[0] == name), None)
        if not probe or not probe[1]:
            sys.exit(f"Missing MPS AIR for {name}")
        if name.startswith("onesweep_") and not probe[3] and not probe[4].startswith("timeout compile "):
            sys.exit(f"OneSweep lowering failed {probe}")
    if any("compiler signal" in row[4] for row in kernels):
        sys.exit("MPS compiler terminated by signal")
    required = {"generate_keypoint_list", "batchNormSimpleBufferCopy", "batchNormSimpleBufferFillFloat",
                "equalize_bins_1x1_rgba_image", "ndArrayIdentityComplexF32", "canny_trace_edges",
                "lanczosHorizontalScale", "lanczosVerticalScale", "MatrixSumRemainder_half",
                "MatrixSumRemainder_float", "findBestSplitKernel32", "findBestSplitKernel64",
                "DilateFilter4", "ErodeFilter4", "NDArrayGridSampleInputGradient", "single_pass_scan_float_float",
                "MPSMatrixLUColumnScale", "MPSMatrixLUUpdate", "gradientNormalize_lines", "generateDistances",
                "gradientCombine_lines", "mergeLines_parallel", "new_distance_transform_refRight",
                "dequant_mx_fp6_e2m3_fp8_e8m0_32", "encodeNode0Kernel", "ndArrayMathUnary",
                "reduce_array_argument_min_feature_channels_quadshuffle_rgba_uint",
                "k1xNRGBA1X6Yf", "kNx1RGBA6X1Yh", "ndArrayPadGradient", "MPSCNNMath_Arithmetic"}
    # Verify shared-pointer PHIs on a short kernel. Also track the large
    # convolution explicitly when it exhausts the per-entry budget.
    convolution = next(row for row in kernels if row[0] == "cnnConvArray_1xIn_8xOut_1_1")
    if not convolution[3] and not convolution[4].startswith("timeout compile "):
        sys.exit(f"Convolution lowering failed {convolution}")
    print("Convolution probe", convolution)
    missing = required - {row[0] for row in kernels if row[3]}
    if missing:
        sys.exit(f"Missing MPS ISA for {sorted(missing)}")
    air, nir, isa = (sum(bool(row[i]) for row in kernels) for i in (1, 2, 3))
    print(f"Completed AIR={air} NIR={nir} ISA={isa}/{len(kernels)} ({100*isa/len(kernels):.2f}%)")
    if air < 3217 or min(nir, isa) < 2592 or not all(ok for _, ok in exports):
        sys.exit(f"MPS coverage below minimum AIR={air} NIR={nir} ISA={isa}")


if __name__ == "__main__":
    check(*sys.argv[1:])
