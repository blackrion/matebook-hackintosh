"""Diagnose the running board or evaluate an externally collected run."""

import argparse, json, subprocess, sys, re
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "frame-pacing"))
from scheduler_qos_bench import placement_delta
from report import TILE, e1_ok, finite, report, tile_ok


def sysctl(key):
    r = subprocess.run(["sysctl", "-n", "debug." + key], text=True, capture_output=True)
    return r.stdout.strip() if not r.returncode else None


def live():
    raw = {
        k: sysctl(k)
        for k in (
            "intelxefb_pacing",
            "intelxefb_frame_trace_summary",
            "intelxefb_tile4_stats",
            "intelxe.surfvram_stats",
            "intelxe.disp_boost_stats",
            "flmhpm.route",
            "flmhpm.smc",
            "nmxaccel_present_window",
            "nmxaccel_present_us",
            "nmxaccel_vbl_miss",
        )
    }

    def number(key, pattern):
        m = re.search(pattern, raw[key] or "")
        return int(m[1]) if m else None

    return dict(
        raw=raw,
        route=number("flmhpm.route", r"^(\d+)$"),
        e1=number("intelxe.surfvram_stats", r"surfvram (\d+)"),
        age_ms=number("flmhpm.smc", r"\bage_ms=(\d+)"),
    )


SMC_DOMAINS = ("pkg_temp", "gt_temp", "p_pkg", "p_ia", "p_gt", "fan0", "fan1")


def smc_domains(raw):
    """Keep legacy readings visible without treating ambiguous zeros as valid."""
    text = raw.get("flmhpm.smc") if isinstance(raw, dict) else None
    fields = {}
    for token in text.split() if isinstance(text, str) else ():
        key, sep, value = token.partition("=")
        if sep:
            fields[key] = value if key not in fields else ""
    fans = fields.get("fans", "").split("/")
    result = {}
    for name in SMC_DOMAINS:
        state = fields.get(name + "_state")
        age = fields.get(name + "_age_ms", "")
        age = int(age) if re.fullmatch(r"[0-9]{1,20}", age) else None
        value = fields.get(name)
        if value is None and name.startswith("fan") and len(fans) == 2:
            value = fans[int(name[-1])]
        suffix = "mW" if name.startswith("p_") else ""
        match = re.fullmatch(r"(-?[0-9]{1,6})" + suffix, value or "")
        value = int(match[1]) if match else None
        limit = 250000 if suffix else 65535 if name.startswith("fan") else 255
        status = "unverified"
        if state in ("hw_read_failed", "stale") or (value is not None and value < 0):
            status = "failed"
        elif state == "valid" and age is not None and value is not None:
            status = "valid" if age <= 2000 and value <= limit else "failed"
        vsmc = fields.get("vsmc")
        if (vsmc is not None and vsmc != "1") or (status == "valid" and vsmc != "1"):
            status = "failed"
        if (name == "gt_temp" and fields.get("gt_valid") == "0") or (
            name.startswith("fan") and fields.get("fan_valid") == "0"
        ):
            status = "failed"
        result[name] = dict(state=state, age_ms=age, value=value, status=status)
    return result


def nonempty(x):
    return isinstance(x, str) and bool(x.strip())


def independent(stats):
    if len(stats) != 3 or len({r["run_id"].strip() for r in stats}) != 3:
        return False
    if any(a["epoch"] > b["epoch"] for a, b in zip(stats, stats[1:])):
        return False
    ordered = sorted(stats, key=lambda r: (r["epoch"], r["a_scan_n"]))
    return all(
        a["epoch"] != b["epoch"]
        or (a["b_scan_n"] <= b["a_scan_n"] and a["b_flip_n"] <= b["a_flip_n"])
        for a, b in zip(ordered, ordered[1:])
    )


def fields_match(raw, evidence):
    return all(
        k not in raw or (type(raw[k]) is int and raw[k] == evidence.get(k))
        for k in (*TILE, "e1", "vbl_miss")
    )


def raw_matches(evidence, runs):
    raw = evidence.get("raw", {})
    if not isinstance(raw, dict):
        return False
    if not fields_match(raw, evidence) or not all(
        fields_match(run[side], evidence)
        for run in runs for side in ("before", "after")
    ):
        return False
    if "intelxefb_tile4_stats" in raw and not tile_ok(raw["intelxefb_tile4_stats"]):
        return False
    if "intelxe.surfvram_stats" in raw and not e1_ok(raw["intelxe.surfvram_stats"]):
        return False
    if "nmxaccel_vbl_miss" in raw:
        miss = raw["nmxaccel_vbl_miss"]
        if isinstance(miss, str) and miss.isdecimal():
            miss = int(miss)
        if type(miss) is not int or miss != runs[-1]["after"]["nmxaccel_vbl_miss"]:
            return False
    return True


def evaluate(e):
    def between(key, lo, hi):
        x = e.get(key)
        return finite(x) and lo <= x <= hi

    def yes(*keys):
        return all(e.get(k) is True for k in keys)

    def zero(*keys):
        return all(between(k, 0, 0) for k in keys)

    def positive(k):
        return between(k, 1, 10**12)

    runs = e.get("drag", [])
    try:
        stats = [report(x) for x in runs]
        windows_ok = all(r["ultimate"] for r in stats) and independent(stats)
        raw_ok = windows_ok and raw_matches(e, runs)
    except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
        stats = []
        windows_ok = raw_ok = False
    n, ui, bg = (e.get(k) for k in ("samples_each", "ui_p", "bg_p"))
    domains = smc_domains(e.get("raw"))
    smc_valid = all(d["status"] == "valid" for d in domains.values())
    hc = e.get("intel_hybrid_cores")
    if not isinstance(hc, dict):
        hc = {}
    placement = placement_delta(hc.get("before"), hc.get("after"))
    layers = {
        "display": windows_ok
        and all(x["no_vbl_miss"] and x["seconds"] >= 30 for x in stats)
        and zero("poll_fallback", "vbl_miss"),
        "tile4": raw_ok
        and all(x.get("direct_scanout") and x.get("e1_active") for x in stats)
        and between("e1", 2, 2)
        and between("dpt_enabled", 1, 1)
        and positive("t4_flips")
        and positive("imports")
        and zero(
            "copy_failures", "plane_faults", "underruns", "ats_faults", "fault_fallback"
        ),
        "gpu": positive("present_n")
        and positive("floor_mhz")
        and between("mark_p99_us", 0, 8333)
        and between("fence_p99_us", 0, 8333)
        and zero("fence_timeout"),
        "scheduler": placement["status"] == "observed"
        and between("route", 1, 1)
        and all(type(v) is int for v in (n, ui, bg))
        and positive("samples_each")
        and 0 <= ui <= n
        and 0 <= bg <= n
        and between("ui_residency", 0.95, 1)
        and between("spill_penalty", 0, 0.2)
        and abs(ui / n - e["ui_residency"]) <= 1e-6
        and abs(0.2 * bg / n - e["spill_penalty"]) <= 1e-6
        and 100 * ui - 20 * bg >= 95 * n
        and e["ui_residency"] - e["spill_penalty"] >= 0.95
        and between("pipe_rtt_p99_us", 0, 1000),
        "compositor": positive("ws_frames")
        and positive("metal_cache_hits")
        and zero("ws_late", "hot_compiles"),
        "io": between("age_ms", 0, 2000)
        and e.get("synthetic", False) is False
        and positive("cycles")
        and zero("overloads", "late", "io_errors")
        and smc_valid and e.get("smc_valid", True) is True,
    }
    standards = {
        "graphics": layers["display"]
        and layers["tile4"]
        and layers["gpu"]
        and layers["compositor"],
        "compute_media": between("passed", 21, 21)
        and e.get("failed") == []
        and yes("mps", "vision", "vt_encode", "vt_decode", "cold_start"),
        "cpu": layers["scheduler"],
        "input_audio": layers["io"] and yes("gestures", "keyboard", "camera"),
        "network_storage": yes("wifi", "bluetooth", "nvme", "usb_c", "thunderbolt"),
        "power": yes("idle", "thermal", "wake"),
    }
    ref = e.get("apple", {})
    if not isinstance(ref, dict):
        ref = {}

    def comparable(k):
        row = ref.get(k) if isinstance(ref, dict) else None
        if not isinstance(row, dict) or not all(nonempty(row.get(j)) for j in ("metric", "unit")):
            return False
        pair = [row.get(j) for j in ("native", "local")]
        if not all(
            finite(x) and x > 0 for x in pair
        ):
            return False
        return (row.get("direction") == "higher" and pair[1] >= pair[0]) or (
            row.get("direction") == "lower" and pair[1] <= pair[0]
        )

    parity = {k: comparable(k) for k in standards}
    return dict(
        layers=layers,
        smc_domains=domains,
        placement=placement,
        smc_valid=smc_valid,
        standards=standards,
        apple=parity,
        drag=stats,
        signoff=all(layers.values())
        and all(standards.values())
        and all(parity.values())
        and all(nonempty(ref.get(j)) for j in ("model", "build", "protocol")),
    )


if __name__ == "__main__":
    a = argparse.ArgumentParser()
    a.add_argument("--mode", choices=["diagnose", "signoff"], default="diagnose")
    a.add_argument("--quick", action="store_true")
    a.add_argument("--json", action="store_true")
    a.add_argument("--evidence", type=Path)
    args = a.parse_args()
    try:
        data = json.loads(args.evidence.read_text()) if args.evidence else live()
        if not isinstance(data, dict):
            raise ValueError("expected evidence object")
    except (ValueError, OSError) as exc:
        print(json.dumps(dict(signoff=False, error=str(exc))))
        sys.exit(1)
    result = evaluate(data)
    if not args.evidence:
        result["local"] = {
            k: v for k, v in data.items() if not args.quick or k != "raw"
        }
    print(json.dumps(result, indent=None if args.json else 2))
    sys.exit(int(args.mode == "signoff" and not result["signoff"]))
