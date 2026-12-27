"""Version 1 drag evidence & Issue #1/#4 120 Hz sign-off evaluator.

Counter deltas are valid only within one hardware FrameTrace epoch; any
cross-epoch window is explicitly rejected. Supports both single-round drag
JSON and multi-round (e.g. 3x30s) drag sign-off series while remaining 100%
backward compatible with existing callers (`ui_smoothness_6layer.py`,
`test_suite.py`, and single-file CLI invocation).
"""

import argparse
import json
import math
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "perf-suite"))
from probe_manifest import visible_120hz


def counters(raw):
    row = {}
    for key, value in re.findall(r"\b(\w+)=(\d+)(?=$|[\s,;|)])", raw or ""):
        if key in row or int(value) >= 2**64:
            raise ValueError("duplicate or oversized counter")
        row[key] = int(value)
    return row


def finite(x):
    try:
        return type(x) in (int, float) and math.isfinite(x)
    except OverflowError:
        return False


TILE = dict(dpt_enabled=1, fault_fallback=0, underruns=0, plane_faults=0, ats_faults=0)
MARK_P99_BUDGET_US = 8333


def tile_ok(raw):
    row = counters(raw)
    return all(row.get(k) == v for k, v in TILE.items())


def e1_ok(raw):
    return re.findall(r"\bsurfvram\s+(\S+)", raw or "") == ["2"]


def parse_present_window(raw):
    """Parse debug.nmxaccel_present_window into structured numeric sections.

    Example input:
      mark n 256 p50 5034 p95 7946 p99 8960 max 9700 over_8333us 11 over_16667us 0 |
      flip n 256 p50 3262 p95 7104 p99 7783 max 8134 over_8333us 0 over_16667us 0 |
      total n 256 p50 8313 p95 13418 p99 13611 max 13778 over_8333us 47 over_16667us 0 |
      wait_src present_max_us=101072 other_max_us=101008 pending_timeouts=6
    """
    if not isinstance(raw, str) or not raw.strip():
        return None
    parsed = {}
    for part in raw.split("|"):
        tokens = part.strip().split()
        if not tokens:
            continue
        section = tokens[0]
        if section in ("mark", "flip", "total"):
            fields = {}
            idx = 1
            while idx + 1 < len(tokens):
                key, val = tokens[idx], tokens[idx + 1]
                if not re.fullmatch(r"\d+", val):
                    raise ValueError(f"invalid present_window value for {section}.{key}")
                num = int(val)
                if num >= 2**64:
                    raise ValueError("oversized present_window counter")
                fields[key] = num
                idx += 2
            if fields:
                parsed[section] = fields
        elif section == "wait_src":
            parsed[section] = counters(" ".join(tokens[1:]))
    return parsed or None


def _percentile(sorted_vals, pct):
    idx = max(0, min(len(sorted_vals) - 1, math.ceil(len(sorted_vals) * pct / 100.0) - 1))
    return sorted_vals[idx]


def _interval_summary(dt):
    ordered = sorted(dt)
    n = len(ordered)
    over_10_42 = sum(1 for x in ordered if x > 10.42)
    over_12_50 = sum(1 for x in ordered if x > 12.50)
    over_16_67 = sum(1 for x in ordered if x > 16.67)
    return dict(
        p50_ms=_percentile(ordered, 50),
        p95_ms=_percentile(ordered, 95),
        p99_ms=_percentile(ordered, 99),
        max_interval_ms=ordered[-1],
        over_10_42_pct=100.0 * over_10_42 / n,
        over_12_50_pct=100.0 * over_12_50 / n,
        over_16_67_pct=100.0 * over_16_67 / n,
    )


def _extract_plane_faults(snapshots):
    vals = []
    for snap in snapshots:
        row = counters(snap.get("intelxefb_tile4_stats"))
        if "plane_faults" in row:
            vals.append(row["plane_faults"])
    if len(vals) != 2:
        return None
    if vals[1] < vals[0]:
        raise ValueError("plane_faults decreased across window")
    return max(vals[0], vals[1])


def _extract_present_metrics(after_snap):
    raw = after_snap.get("nmxaccel_present_window") if isinstance(after_snap, dict) else None
    pw = parse_present_window(raw)
    if not pw:
        return dict(mark_p99_us=None, mark_over_8333us=None, flip_p99_us=None, total_p99_us=None)
    mark = pw.get("mark", {})
    flip = pw.get("flip", {})
    total = pw.get("total", {})
    return dict(
        mark_p99_us=mark.get("p99"),
        mark_over_8333us=mark.get("over_8333us"),
        flip_p99_us=flip.get("p99"),
        total_p99_us=total.get("p99"),
    )


def _metrics_consistent(doc, summary):
    m = doc.get("metrics")
    if m is None:
        return True
    if not isinstance(m, dict):
        return False
    for key, src_key in (("over_16.67_pct", "over_16_67_pct"), ("p99_ms", "p99_ms")):
        if key in m:
            val = m[key]
            if not finite(val) or abs(val - summary[src_key]) > 1e-2:
                return False
    return True


def _issue_verdict(result):
    same_epoch = "gap" not in result and "epoch" in result and "pipe" in result
    r_flip = result.get("R_flip")
    r_scan = result.get("R_scan")
    plane_faults = result.get("plane_faults")
    over_16_67_pct = result.get("over_16.67_pct")
    mark_p99_us = result.get("mark_p99_us")

    issue1_checks = dict(
        same_epoch=same_epoch,
        visible_120hz=result.get("visible_120hz") is True,
        r_flip_ok=r_flip is not None and r_flip >= 0.999,
        r_scan_ok=r_scan is not None and r_scan >= 0.999,
        direct_scanout=bool(result.get("direct_scanout")),
        tile_ok=bool(result.get("tile_ok")),
        plane_faults_zero=plane_faults == 0 and bool(result.get("tile_ok")),
        over_16_67_zero=over_16_67_pct is not None and over_16_67_pct == 0.0,
        no_vbl_miss=bool(result.get("no_vbl_miss")),
        engineering=bool(result.get("engineering")),
    )
    issue1_pass = all(issue1_checks.values())

    if mark_p99_us is None or not result.get("visible_120hz") or not same_epoch:
        issue4_status = "UNVERIFIED"
        issue4_ok = False
    elif mark_p99_us <= MARK_P99_BUDGET_US:
        issue4_status = "PASS"
        issue4_ok = True
    else:
        issue4_status = "FAIL"
        issue4_ok = False

    return dict(
        issue1=dict(**issue1_checks, status="PASS" if issue1_pass else "FAIL", **{"pass": issue1_pass}),
        issue4=dict(
            mark_p99_us=mark_p99_us,
            budget_us=MARK_P99_BUDGET_US,
            mark_p99_ok=issue4_ok,
            status=issue4_status,
            **{"pass": issue4_ok},
        ),
    )


def report(doc):
    if not isinstance(doc, dict):
        raise ValueError("expected drag run object")
    if not isinstance(doc.get("run_id"), str) or not doc["run_id"].strip():
        raise ValueError("missing run ID")
    if type(doc.get("schema")) is not int or doc.get("schema") != 1 or doc.get("target_hz") != 120:
        raise ValueError("schema")
    dt = doc["interval_ms"]
    if not isinstance(dt, list) or not dt or not all(finite(x) and x > 0 for x in dt):
        raise ValueError("intervals")
    seconds = math.fsum(dt) / 1000
    if seconds <= 1e-9:
        raise ValueError("duration too small")
    iv = _interval_summary(dt)
    metrics_ok = _metrics_consistent(doc, iv)
    result = dict(
        run_id=doc["run_id"],
        callback_fps=len(dt) / seconds,
        seconds=seconds,
        p50_ms=iv["p50_ms"],
        p95_ms=iv["p95_ms"],
        p99_ms=iv["p99_ms"],
        max_interval_ms=iv["max_interval_ms"],
        metrics_consistent=metrics_ok,
        clock=doc.get("clock"),
        quick=doc.get("quick", False),
        synthetic=doc.get("synthetic", False),
        visible_120hz=visible_120hz(doc, len(dt), 2),
        engineering=False,
        ultimate=False,
    )
    result["over_10.42_pct"] = iv["over_10_42_pct"]
    result["over_16.67_pct"] = iv["over_16_67_pct"]

    before, after = doc["before"], doc["after"]
    if not isinstance(before, dict) or not isinstance(after, dict):
        raise ValueError("missing before/after snapshot")

    present = _extract_present_metrics(after)
    result.update(present)
    result["plane_faults"] = _extract_plane_faults([before, after])

    a, b = [
        counters(snap.get("intelxefb_frame_trace_summary"))
        for snap in (before, after)
    ]
    if not a or not b:
        out = dict(result, gap="hardware summary missing")
        out["issue_signoff"] = _issue_verdict(out)
        return out
    if any(k not in a or a[k] != b.get(k) for k in ("pipe", "epoch")):
        out = dict(result, gap="epoch/pipe changed")
        out["issue_signoff"] = _issue_verdict(out)
        return out
    result.update(pipe=a["pipe"], epoch=a["epoch"])
    rates = []
    for key in ("scan", "flip"):
        if not all(key + suffix in row for row in (a, b) for suffix in ("_n", "_dhw1")):
            out = dict(result, gap="partial summary")
            out["issue_signoff"] = _issue_verdict(out)
            return out
        n = b[key + "_n"] - a[key + "_n"]
        good = b[key + "_dhw1"] - a[key + "_dhw1"]
        intervals = n - int(a[key + "_n"] == 0)
        if n < 2 or not 0 <= good <= intervals:
            out = dict(result, gap="invalid counter delta")
            out["issue_signoff"] = _issue_verdict(out)
            return out
        if key == "flip":
            bins = ("flip_dhw2", "flip_dhw_gt2")
            if any(k not in row for k in bins for row in (a, b)):
                out = dict(result, gap="missing flip histogram")
                out["issue_signoff"] = _issue_verdict(out)
                return out
            other = [b[k] - a[k] for k in bins]
            if min(other) < 0 or good + sum(other) != intervals:
                out = dict(result, gap="inconsistent flip histogram")
                out["issue_signoff"] = _issue_verdict(out)
                return out
        result["a_" + key + "_n"] = a[key + "_n"]
        result["b_" + key + "_n"] = b[key + "_n"]
        result[key + "_good"] = good
        result[key + "_intervals"] = intervals
        rates.append(good / intervals)
        result["R_" + key] = good / intervals
        result[key + "_hz"] = n / seconds
        result[key + "_n"] = n
    result["direct_scanout"] = all(
        k in b and k in a and b[k] - a[k] == result["flip_n"]
        for k in ("tile4_n", "dpt_n")
    )
    snapshots = [before, after]
    result["tile_ok"] = all(
        tile_ok(x.get("intelxefb_tile4_stats")) for x in snapshots
    )
    result["e1_active"] = all(e1_ok(x.get("intelxe.surfvram_stats")) for x in snapshots)
    miss = [x.get("nmxaccel_vbl_miss") for x in snapshots]
    result["no_vbl_miss"] = (
        all(type(x) is int and x >= 0 for x in miss) and miss[0] == miss[1]
    )
    valid = (
        metrics_ok
        and result["visible_120hz"]
        and result["clock"] == "CADisplayLink"
        and result["synthetic"] is False
        and result["tile_ok"]
        and seconds >= 2
        and max(dt) <= 16.67
        and all(119 <= result[k] <= 121 for k in ("callback_fps", "scan_hz", "flip_hz"))
    )
    out = dict(
        result,
        engineering=valid and min(rates) >= 0.999,
        ultimate=valid and min(rates) == 1 and max(dt) <= 10.42,
    )
    out["issue_signoff"] = _issue_verdict(out)
    return out


def check_epoch_non_overlapping(rounds):
    """Verify monotonic FrameTrace epochs and non-overlapping same-epoch counters."""
    if any(a["epoch"] > b["epoch"] for a, b in zip(rounds, rounds[1:])):
        return False, "epoch decreased across rounds"
    ordered = sorted(rounds, key=lambda r: (r["epoch"], r["a_scan_n"]))
    for a, b in zip(ordered, ordered[1:]):
        if a["epoch"] == b["epoch"] and (a["b_scan_n"] > b["a_scan_n"] or a["b_flip_n"] > b["a_flip_n"]):
            return False, "overlapping same-epoch FrameTrace counters"
    return True, None


def report_series(docs, *, required_rounds=3, min_round_seconds=30.0, require_mark_p99=True):
    """Evaluate a multi-round drag series (default 3x30s) for Issue #1/#4 sign-off.

    Explicitly rejects any round with a cross-epoch FrameTrace delta, duplicate
    run_id, decreasing epoch, or overlapping same-epoch scan/flip counters.
    """
    if not isinstance(docs, list) or not docs:
        raise ValueError("expected non-empty list of drag runs")
    if required_rounds < 1 or not finite(min_round_seconds) or min_round_seconds <= 0:
        raise ValueError("invalid series thresholds")

    rounds = [report(d) for d in docs]
    reasons = []

    if len(rounds) < required_rounds:
        reasons.append(f"insufficient rounds ({len(rounds)} < {required_rounds})")

    run_ids = [r["run_id"].strip() for r in rounds]
    distinct_run_ids = len(set(run_ids)) == len(rounds)
    if not distinct_run_ids:
        reasons.append("duplicate run_id across rounds")
    for i, r in enumerate(rounds):
        if not r["visible_120hz"] or r["clock"] != "CADisplayLink":
            reasons.append(f"round[{i}]: visible 120 Hz CADisplayLink window not confirmed")
        if r["quick"] is not False or r["synthetic"] is not False:
            reasons.append(f"round[{i}]: smoke or synthetic sample")
        if "gap" not in r and not all(119 <= r[k] <= 121 for k in ("callback_fps", "scan_hz", "flip_hz")):
            reasons.append(f"round[{i}]: callback, scan or flip rate outside 119–121 Hz")

    gaps = [f"round[{i}]: {r['gap']}" for i, r in enumerate(rounds) if "gap" in r]
    if gaps:
        reasons.extend(gaps)

    # Check monotonic epochs and non-overlapping same-epoch counter intervals.
    non_overlapping = True
    all_same_epoch = False
    if not gaps:
        epochs = [(r["pipe"], r["epoch"]) for r in rounds]
        all_same_epoch = len(set(epochs)) == 1
        non_overlapping, overlap_reason = check_epoch_non_overlapping(rounds)
        if not non_overlapping and overlap_reason:
            reasons.append(overlap_reason)
    else:
        non_overlapping = False

    total_seconds = math.fsum(r["seconds"] for r in rounds)
    min_sec = min(r["seconds"] for r in rounds)
    if min_sec < min_round_seconds:
        reasons.append(f"round duration {min_sec:.2f}s < {min_round_seconds:.2f}s")

    # Aggregate FrameTrace ratios when all rounds have valid deltas.
    if not gaps:
        scan_good = sum(r["scan_good"] for r in rounds)
        scan_iv = sum(r["scan_intervals"] for r in rounds)
        flip_good = sum(r["flip_good"] for r in rounds)
        flip_iv = sum(r["flip_intervals"] for r in rounds)
        agg_r_scan = scan_good / scan_iv
        agg_r_flip = flip_good / flip_iv
        min_r_scan = min(r["R_scan"] for r in rounds)
        min_r_flip = min(r["R_flip"] for r in rounds)
    else:
        agg_r_scan = agg_r_flip = min_r_scan = min_r_flip = None

    direct_scanout_all = not gaps and all(r.get("direct_scanout") for r in rounds)
    tile_ok_all = not gaps and all(r.get("tile_ok") for r in rounds)
    no_vbl_miss_all = not gaps and all(r.get("no_vbl_miss") for r in rounds)
    e1_all = not gaps and all(r.get("e1_active") for r in rounds)
    plane_fault_vals = [r["plane_faults"] for r in rounds if r.get("plane_faults") is not None]
    plane_faults_max = max(plane_fault_vals) if len(plane_fault_vals) == len(rounds) else None
    max_over_16_67 = max(r["over_16.67_pct"] for r in rounds)
    max_interval_ms = max(r["max_interval_ms"] for r in rounds)

    mark_vals = [r["mark_p99_us"] for r in rounds]
    if not gaps and all(v is not None for v in mark_vals) and all(
            r["visible_120hz"] and r["clock"] == "CADisplayLink"
            and r["quick"] is False and r["synthetic"] is False for r in rounds):
        max_mark_p99 = max(mark_vals)
        issue4_ok = max_mark_p99 <= MARK_P99_BUDGET_US
        issue4_status = "PASS" if issue4_ok else "FAIL"
        if not issue4_ok:
            reasons.append(f"max mark_p99_us {max_mark_p99} > {MARK_P99_BUDGET_US}")
    else:
        max_mark_p99 = None
        issue4_ok = False
        issue4_status = "UNVERIFIED"
        if require_mark_p99:
            reasons.append("missing nmxaccel_present_window mark_p99_us telemetry or unverified window")

    if not gaps:
        if min_r_flip < 0.999:
            reasons.append(f"min R_flip {min_r_flip:.6f} < 0.999")
        if min_r_scan < 0.999:
            reasons.append(f"min R_scan {min_r_scan:.6f} < 0.999")
        if not direct_scanout_all:
            reasons.append("direct_scanout not 100% across rounds")
        if not tile_ok_all or plane_faults_max != 0:
            reasons.append(f"tile_ok={tile_ok_all} plane_faults={plane_faults_max}")
        if not no_vbl_miss_all:
            reasons.append("nmxaccel_vbl_miss increased during drag window")
    if max_over_16_67 > 0.0:
        reasons.append(f"over_16.67_pct {max_over_16_67:.3f}% > 0")

    independent_ok = (distinct_run_ids and non_overlapping and not gaps
                      and all(r["quick"] is False and r["synthetic"] is False for r in rounds))
    engineering = independent_ok and all(r["engineering"] for r in rounds)
    ultimate = (
        independent_ok
        and len(rounds) >= required_rounds
        and min_sec >= min_round_seconds
        and all(r["ultimate"] for r in rounds)
    )
    issue1_pass = (
        engineering
        and len(rounds) >= required_rounds
        and min_sec >= min_round_seconds
        and direct_scanout_all
        and tile_ok_all
        and plane_faults_max == 0
        and no_vbl_miss_all
        and max_over_16_67 == 0.0
        and min_r_flip is not None and min_r_flip >= 0.999
        and min_r_scan is not None and min_r_scan >= 0.999
    )
    signoff = issue1_pass and (issue4_ok if require_mark_p99 else issue4_status != "FAIL")

    return dict(
        mode="series",
        rounds_count=len(rounds),
        required_rounds=required_rounds,
        total_seconds=total_seconds,
        min_round_seconds=min_sec,
        distinct_run_ids=distinct_run_ids,
        non_overlapping=non_overlapping,
        all_rounds_same_epoch=all_same_epoch,
        R_scan=agg_r_scan,
        min_R_scan=min_r_scan,
        R_flip=agg_r_flip,
        min_R_flip=min_r_flip,
        direct_scanout=direct_scanout_all,
        tile_ok=tile_ok_all,
        e1_active=e1_all,
        plane_faults=plane_faults_max,
        no_vbl_miss=no_vbl_miss_all,
        max_interval_ms=max_interval_ms,
        mark_p99_us=max_mark_p99,
        engineering=engineering,
        ultimate=ultimate,
        signoff=signoff,
        issue_signoff=dict(
            issue1=dict(status="PASS" if issue1_pass else "FAIL", **{"pass": issue1_pass}),
            issue4=dict(
                mark_p99_us=max_mark_p99,
                budget_us=MARK_P99_BUDGET_US,
                mark_p99_ok=issue4_ok,
                status=issue4_status,
                **{"pass": issue4_ok},
            ),
        ),
        reasons=reasons,
        rounds=rounds,
        **{"over_16.67_pct": max_over_16_67},
    )


def _load_inputs(paths):
    docs = []
    multi_input = len(paths) > 1
    for path in paths:
        with open(path) as f:
            data = json.load(f)
        if isinstance(data, list):
            multi_input = True
            docs.extend(data)
        elif isinstance(data, dict) and isinstance(data.get("runs"), list):
            multi_input = True
            docs.extend(data["runs"])
        elif isinstance(data, dict) and isinstance(data.get("drag"), list):
            multi_input = True
            docs.extend(data["drag"])
        else:
            docs.append(data)
    return docs, multi_input


def _main(argv=None):
    parser = argparse.ArgumentParser(
        description="Evaluate single-round or 3x30s 120 Hz drag pacing & same-epoch FrameTrace sign-off."
    )
    parser.add_argument("inputs", nargs="*", help="One or more drag JSON files (or a JSON list/bundle)")
    parser.add_argument("--series", action="store_true", help="Force multi-round series evaluation")
    parser.add_argument("--require-rounds", type=int, default=3, help="Required rounds for series sign-off (default: 3)")
    parser.add_argument("--min-seconds", type=float, default=30.0, help="Minimum seconds per round for series sign-off (default: 30)")
    parser.add_argument("--quick", action="store_true", help="Use 2s minimum round duration for quick series verification")
    parser.add_argument("--require-mark-p99", action="store_true", help="Require nmxaccel_present_window mark_p99_us <= 8333 for pass exit code")
    args = parser.parse_args(argv)

    try:
        if not args.inputs:
            raise IndexError("missing input JSON path")
        docs, is_multi = _load_inputs(args.inputs)
        if args.series or is_multi:
            min_sec = 2.0 if args.quick else args.min_seconds
            out = report_series(
                docs,
                required_rounds=args.require_rounds,
                min_round_seconds=min_sec,
                require_mark_p99=True,
            )
            ok = bool(out["signoff"])
        else:
            out = report(docs[0])
            ok = bool(out["engineering"])
            if args.require_mark_p99:
                ok = ok and out["issue_signoff"]["issue1"]["pass"] and out["issue_signoff"]["issue4"]["pass"]
    except (IndexError, OSError, KeyError, TypeError, ValueError, AttributeError, OverflowError) as exc:
        out = dict(signoff=False, engineering=False, ultimate=False, error=str(exc))
        ok = False
    print(json.dumps(out, indent=2, allow_nan=False))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(_main())
