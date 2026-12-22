"""Version 1 drag evidence. Counter deltas are valid only within one epoch."""

import json, math, re, sys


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


def tile_ok(raw):
    row = counters(raw)
    return all(row.get(k) == v for k, v in TILE.items())


def e1_ok(raw):
    return re.findall(r"\bsurfvram\s+(\S+)", raw or "") == ["2"]


def report(doc):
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
    result = dict(
        run_id=doc["run_id"],
        callback_fps=len(dt) / seconds,
        seconds=seconds,
        engineering=False,
        ultimate=False,
    )
    a, b = [
        counters(doc[t].get("intelxefb_frame_trace_summary"))
        for t in ("before", "after")
    ]
    if not a or not b:
        return dict(result, gap="hardware summary missing")
    if any(k not in a or a[k] != b.get(k) for k in ("pipe", "epoch")):
        return dict(result, gap="epoch/pipe changed")
    result.update(pipe=a["pipe"], epoch=a["epoch"])
    rates = []
    for key in ("scan", "flip"):
        if not all(key + suffix in row for row in (a, b) for suffix in ("_n", "_dhw1")):
            return dict(result, gap="partial summary")
        n = b[key + "_n"] - a[key + "_n"]
        good = b[key + "_dhw1"] - a[key + "_dhw1"]
        intervals = n - int(a[key + "_n"] == 0)
        if n < 2 or not 0 <= good <= intervals:
            return dict(result, gap="invalid counter delta")
        if key == "flip":
            bins = ("flip_dhw2", "flip_dhw_gt2")
            if any(k not in row for k in bins for row in (a, b)):
                return dict(result, gap="missing flip histogram")
            other = [b[k] - a[k] for k in bins]
            if min(other) < 0 or good + sum(other) != intervals:
                return dict(result, gap="inconsistent flip histogram")
        result["a_" + key + "_n"] = a[key + "_n"]
        result["b_" + key + "_n"] = b[key + "_n"]
        rates.append(good / intervals)
        result["R_" + key] = good / intervals
        result[key + "_hz"] = n / seconds
        result[key + "_n"] = n
    result["direct_scanout"] = all(
        k in b and k in a and b[k] - a[k] == result["flip_n"]
        for k in ("tile4_n", "dpt_n")
    )
    snapshots = [doc["before"], doc["after"]]
    result["tile_ok"] = all(
        tile_ok(x.get("intelxefb_tile4_stats")) for x in snapshots
    )
    result["e1_active"] = all(e1_ok(x.get("intelxe.surfvram_stats")) for x in snapshots)
    miss = [x.get("nmxaccel_vbl_miss") for x in snapshots]
    result["no_vbl_miss"] = (
        all(type(x) is int and x >= 0 for x in miss) and miss[0] == miss[1]
    )
    valid = (
        result["tile_ok"]
        and seconds >= 2
        and max(dt) <= 16.67
        and all(119 <= result[k] <= 121 for k in ("callback_fps", "scan_hz", "flip_hz"))
    )
    return dict(
        result,
        engineering=valid and min(rates) >= 0.999,
        ultimate=valid and min(rates) == 1 and max(dt) <= 10.42,
    )


if __name__ == "__main__":
    try:
        with open(sys.argv[1]) as f:
            out = report(json.load(f))
    except (IndexError, OSError, KeyError, TypeError, ValueError, AttributeError, OverflowError) as exc:
        out = dict(signoff=False, engineering=False, ultimate=False, error=str(exc))
    print(json.dumps(out, indent=2, allow_nan=False))
    sys.exit(0 if out["engineering"] else 1)
