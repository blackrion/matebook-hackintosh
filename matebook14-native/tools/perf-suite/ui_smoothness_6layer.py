"""Diagnose the running board or evaluate an externally collected run."""

import argparse, json, subprocess, sys, re
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "frame-pacing"))
from parity_gate import combine, parity_checks, verdict
from scheduler_qos_bench import placement_delta
from mixed_criticality_bench import judge
from smc_snapshot import SMC_DOMAINS, fresh_snapshot, smc_domains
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
            "nmxaccel_present_window",
            "nmxaccel_present_us",
            "nmxaccel_vbl_miss",
        )
    }

    raw["flmhpm.smc"], refresh = fresh_snapshot()

    def number(key, pattern):
        m = re.search(pattern, raw[key] or "")
        return int(m[1]) if m else None

    return dict(
        raw=raw, smc_refresh=refresh,
        route=number("flmhpm.route", r"^(\d+)$"),
        e1=number("intelxe.surfvram_stats", r"surfvram (\d+)"),
        age_ms=number("flmhpm.smc", r"\bage_ms=(\d+)"),
    )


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


def cts_checks(cts):
    checks = {}
    for key in ("compute", "storage", "network", "peripherals", "power_thermal"):
        row = cts.get(key) if isinstance(cts, dict) else None
        if not isinstance(row, dict):
            if isinstance(cts, dict) and key in cts:
                checks[key] = dict(**verdict("UNVERIFIED", "invalid probe"), evidence_mode="unverified")
            continue
        mode = row.get("evidence_mode")
        gaps = row.get("cts_v_required")
        state, reason = "UNVERIFIED", "missing measurements or physical verification"
        if mode == "failed" or row.get("status") == "failed" or any(isinstance(v, dict) and (
                v.get("evidence_mode") == "failed" or v.get("status") == "failed")
                for v in row.values()):
            state, reason = "FAIL", row.get("reason") or "probe failed"
        elif mode == "observed_auto" and not gaps:
            if key == "compute" and row.get("device") and row.get("status") == "observed" and all(
                    isinstance(row.get(k), dict) and row[k].get("status") == "observed"
                    and finite(row[k].get("ms")) and row[k]["ms"] > 0 for k in ("matrix", "blur", "vision")):
                m, b, v = row["matrix"], row["blur"], row["vision"]
                if (all(finite(r.get(k)) for r, k in ((m, "max_abs_error"), (b, "peak"), (b, "neighbor"),
                        (b, "sum"), (v, "dimensions"), (v, "distance"), (v, "rectangles")))
                        and 0 <= m["max_abs_error"] <= 1e-4 and 20 <= b["peak"] <= 65
                        and 0 < b["neighbor"] < b["peak"] and 200 <= b["sum"] <= 300
                        and v["dimensions"] >= 128 and v["rectangles"] >= 1 and 0 <= v["distance"] <= 1e-4):
                    state, reason = "PASS", "MPS and Vision observed"
                else:
                    state, reason = "FAIL", "invalid compute measurements"
            elif key == "storage" and all(finite(row.get(k)) and row[k] > 0 for k in
                    ("write_mib_s", "read_mib_s", "random_4k_p99_us", "samples")):
                state, reason = "PASS", "temporary filesystem I/O observed"
        checks[key] = dict(**verdict(state, reason), evidence_mode=mode, cts_v_required=gaps or [])
    return checks


def evaluate(e):
    observed = cts_checks(e.get("system_cts"))
    modes = {}

    def check(ok, reason):
        return verdict("PASS", "verified") if ok else verdict("FAIL", reason)

    def field(key, predicate):
        if e.get(key) is None:
            return verdict("UNVERIFIED", "missing")
        return check(predicate(e[key]), "invalid or outside threshold")

    def ranges(**limits):
        return {k: field(k, lambda x: finite(x) and lo <= x <= hi)
                for k, (lo, hi) in limits.items()}

    def zero(*keys):
        return ranges(**dict.fromkeys(keys, (0, 0)))

    def positive(*keys):
        return ranges(**dict.fromkeys(keys, (1, 10**12)))

    def yes(*keys):
        result = {}
        for k in keys:
            if k in ("mps", "vision") and "compute" in observed:
                result[k] = observed["compute"]
                modes[k] = result[k]["evidence_mode"]
            else:
                result[k] = field(k, lambda x: x is True)
                if type(e.get(k)) is bool:
                    modes[k] = "declared_boolean"
        return result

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
    missing_drag = runs is None or (
        isinstance(runs, list) and len(stats) == len(runs) < 3
        and all(x["ultimate"] and x["no_vbl_miss"] and x["seconds"] >= 30 for x in stats)
    )
    display = verdict("UNVERIFIED", "missing drag windows") if missing_drag else check(
        windows_ok and all(x["no_vbl_miss"] and x["seconds"] >= 30 for x in stats),
        "invalid windows, pacing, duration or VBlank misses",
    )
    tile = verdict("UNVERIFIED", "missing drag windows") if missing_drag else check(
        raw_ok and all(x.get("direct_scanout") and x.get("e1_active") for x in stats),
        "invalid windows, raw counters, scanout or E1",
    )
    scheduler = ranges(route=(1, 1), samples_each=(1, 10**12), ui_p=(0, 10**12),
                       bg_p=(0, 10**12), ui_residency=(0.95, 1), spill_penalty=(0, 0.2),
                       pipe_rtt_p99_us=(0, 1000))
    if placement["status"] != "observed":
        scheduler["placement"] = verdict("UNVERIFIED", placement["reason"])
    if all(e.get(k) is not None for k in ("samples_each", "ui_p", "bg_p", "ui_residency", "spill_penalty")):
        scheduler["distribution"] = check(
            all(type(v) is int for v in (n, ui, bg))
            and 1 <= n <= 10**12 and 0 <= ui <= n and 0 <= bg <= n
            and finite(e["ui_residency"]) and finite(e["spill_penalty"])
            and abs(ui / n - e["ui_residency"]) <= 1e-6
            and abs(0.2 * bg / n - e["spill_penalty"]) <= 1e-6
            and 100 * ui - 20 * bg >= 95 * n
            and e["ui_residency"] - e["spill_penalty"] >= 0.95,
            "inconsistent counts or score below 0.95",
        )
    io = {**ranges(age_ms=(0, 2000)), **positive("cycles"),
          **zero("overloads", "late", "io_errors"),
          "synthetic": check(e.get("synthetic", False) is False, "synthetic input"),
          "smc_valid": check(e.get("smc_valid", True) is True, "invalid SMC flag")}
    for key, domain in domains.items():
        if domain["status"] != "valid":
            state = "FAIL" if domain["status"] == "failed" else "UNVERIFIED"
            reason = domain["state"] or domain["status"]
            if reason == "valid":
                reason = f"age {domain['age_ms']} ms exceeds 2000 ms" if (
                    domain["age_ms"] is not None and domain["age_ms"] > 2000
                ) else "invalid value or SMC provider"
            io[key] = verdict(state, reason)
    layers = {
        "display": combine(dict(drag=display, **zero("poll_fallback", "vbl_miss"))),
        "tile4": combine(dict(drag=tile, **ranges(e1=(2, 2), dpt_enabled=(1, 1)),
                              **positive("t4_flips", "imports"),
                              **zero("copy_failures", "plane_faults", "underruns",
                                     "ats_faults", "fault_fallback"))),
        "gpu": combine(dict(**positive("present_n", "floor_mhz"),
                            **ranges(mark_p99_us=(0, 8333), fence_p99_us=(0, 8333)),
                            **zero("fence_timeout"))),
        "scheduler": combine(scheduler),
        "compositor": combine(dict(**positive("ws_frames", "metal_cache_hits"),
                                   **zero("ws_late", "hot_compiles"))),
        "io": combine(io),
    }
    standards = {
        "graphics": combine({k: layers[k] for k in ("display", "tile4", "gpu", "compositor")}),
        "compute_media": combine(dict(**ranges(passed=(21, 21)),
                                      failed=field("failed", lambda x: x == []),
                                      **yes("mps", "vision", "vt_encode", "vt_decode", "cold_start"))),
        "cpu": layers["scheduler"],
        "input_audio": combine(dict(io=layers["io"], **yes("gestures", "keyboard", "camera"))),
        "network_storage": combine(yes("wifi", "bluetooth", "nvme", "usb_c", "thunderbolt")),
        "power": combine(yes("idle", "thermal", "wake")),
    }
    if "system_cts" in e and not observed:
        observed["system_cts"] = verdict("UNVERIFIED", "invalid CTS evidence")
    if "mixed_criticality" in e:
        mixed = e["mixed_criticality"]
        mixed = mixed if isinstance(mixed, dict) else {}
        replay = judge(mixed.get("baseline"), mixed.get("loaded"))
        mode = mixed.get("evidence_mode")
        if "failed" in (mode, replay["evidence_mode"]):
            result = verdict("FAIL", mixed.get("reason") or "coexistence thresholds failed")
        elif mode == replay["evidence_mode"] == "observed_auto":
            result = verdict("PASS", "loaded measurements verified")
        else:
            result = verdict("UNVERIFIED", "missing coexistence measurements")
        observed["mixed_criticality"] = dict(**result, evidence_mode=mode)
    for key, groups in {
        "compute": ("compute_media",), "storage": ("network_storage",),
        "network": ("network_storage",), "peripherals": ("input_audio", "network_storage"),
        "power_thermal": ("power",), "mixed_criticality": ("cpu", "input_audio"),
        "system_cts": tuple(standards),
    }.items():
        if key in observed:
            for group in groups:
                standards[group] = combine({group: standards[group], key: observed[key]})
    apple = parity_checks(e.get("apple"))
    checks = dict(layers=layers, standards=standards, apple=apple)
    if observed:
        checks["probes"] = observed
    overall = combine({"local": combine(standards), "apple": combine(apple)})
    flags = {group: {k: v["status"] == "PASS" for k, v in rows.items()}
             for group, rows in checks.items()}
    return dict(**flags, checks=checks, **overall, signoff=overall["status"] == "PASS",
                evidence_mode="mixed" if observed and "declared_boolean" in modes.values() else
                              "structured" if observed else "declared_boolean" if modes else "unverified",
                evidence_modes=modes,
                smc_domains=domains, placement=placement, smc_valid=smc_valid, drag=stats)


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
        print(json.dumps(dict(signoff=False, error=str(exc), **verdict("INCOMPARABLE", str(exc)))))
        sys.exit(1)
    result = evaluate(data)
    if not args.evidence:
        result["local"] = {
            k: v for k, v in data.items() if not args.quick or k != "raw"
        }
    print(json.dumps(result, indent=None if args.json else 2))
    sys.exit(int(args.mode == "signoff" and not result["signoff"]))
