"""Offline comparison of independently collected whole-system evidence."""

from statistics import median
from math import isfinite


# metric, unit, direction. Counts are nonnegative integers, all others positive.
METRICS = {
    "graphics": ("drag_stutters", "count", "lower"),
    "compute_media": ("encode_throughput", "fps", "higher"),
    "cpu": ("pipe_rtt_p99", "us", "lower"),
    "input_audio": ("audio_overloads", "count", "lower"),
    "network_storage": ("sequential_read", "GB/s", "higher"),
    "power": ("idle_power", "W", "lower"),
}


def verdict(status, reason):
    return dict(status=status, reason=reason)


def combine(items):
    for state in ("FAIL", "INCOMPARABLE", "UNVERIFIED"):
        reasons = [f"{key}: {v['reason']}" for key, v in items.items() if v["status"] == state]
        if reasons:
            return verdict(state, "; ".join(reasons))
    return verdict("PASS", "all checks passed")


def text(value):
    return isinstance(value, str) and bool(value.strip())


def context_error(ref):
    if not isinstance(ref, dict):
        return "expected apple object"
    if ref.get("source") != "apple-physical":
        return "source must be apple-physical"
    if ref.get("source_verified") is not True:
        return "manual source verification required"
    if not all(text(ref.get(k)) for k in ("model", "build", "protocol")):
        return "missing model, build or protocol"
    if "virtual" in ref["model"].lower() or ref.get("hypervisor") not in (None, "0", 0):
        return "virtualized model or hypervisor"
    ids = set()
    for side in ("native", "local"):
        group = ref.get(side)
        if not isinstance(group, dict):
            return f"missing {side} context"
        if group.get("kind") in ("vm", "grok-vm") or group.get("hypervisor") not in (None, "0", 0):
            return f"virtualized {side} context"
        if side == "native" and group.get("kind") not in (None, "apple-physical"):
            return "native context kind must be apple-physical"
        if group.get("protocol") != ref["protocol"] or not text(group.get("workload_version")):
            return f"invalid {side} protocol or workload_version"
        resolution = group.get("resolution")
        if not (isinstance(resolution, list) and len(resolution) == 2
                and all(type(v) is int and v > 0 for v in resolution)):
            return f"invalid {side} resolution"
        if group.get("hz") != 120 or group.get("power") not in ("ac", "battery"):
            return f"invalid {side} refresh rate or power"
        runs = group.get("runs")
        if not isinstance(runs, list) or len(runs) > 3:
            return f"expected three {side} runs"
        for run in runs:
            if not isinstance(run, dict) or not text(run.get("run_id")):
                return f"missing {side} run_id"
            key = run["run_id"].strip()
            if key in ids:
                return "duplicate run_id"
            ids.add(key)
    for key in ("workload_version", "resolution", "power"):
        if ref["local"][key] != ref["native"][key]:
            return f"{key} mismatch"


def valid(value, unit):
    if unit == "count":
        return type(value) is int and 0 <= value <= 2**63 - 1
    return type(value) in (int, float) and 0 < value <= 1e12 and isfinite(value)


def compare(ref, key):
    row = ref.get(key)
    if row is None:
        return verdict("UNVERIFIED", "missing comparison")
    metric, unit, direction = METRICS[key]
    if not isinstance(row, dict) or tuple(row.get(k) for k in ("metric", "unit", "direction")) != METRICS[key]:
        return verdict("INCOMPARABLE", f"expected {metric} {unit} {direction}")
    for side in ("native", "local"):
        values = [run.get(key) for run in ref[side]["runs"]]
        if None in values or row.get(side) is None:
            return verdict("UNVERIFIED", f"missing {side} sample or median")
        if not all(valid(x, unit) for x in [*values, row[side]]):
            return verdict("INCOMPARABLE", f"invalid {side} value for {unit}")
        if median(values) != row[side]:
            return verdict("INCOMPARABLE", f"{side} median mismatch")
    ok = row["local"] <= row["native"] if direction == "lower" else row["local"] >= row["native"]
    return verdict("PASS" if ok else "FAIL", f"{metric} local={row['local']} native={row['native']} {unit} ({direction})")


def parity_checks(ref):
    if ref is None or ref == {}:
        return {k: verdict("UNVERIFIED", "missing Apple evidence") for k in METRICS}
    error = context_error(ref)
    if error:
        return {k: verdict("INCOMPARABLE", error) for k in METRICS}
    for side in ("native", "local"):
        if len(ref[side]["runs"]) < 3:
            return {k: verdict("UNVERIFIED", f"missing {side} runs") for k in METRICS}
    return {k: compare(ref, k) for k in METRICS}
