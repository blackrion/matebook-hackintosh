"""Diagnose the running board or evaluate an externally collected run."""

import argparse, json, subprocess, sys, re
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "frame-pacing"))
from parity_gate import combine, parity_checks, verdict
from scheduler_qos_bench import placement_delta
from mixed_criticality_bench import judge
from smc_snapshot import MAX_AGE_MS, SMC_DOMAINS, domain_status, fresh_snapshot, oldest_age_ms, smc_domains
from system_cts_probe import system_cts as collect_system_cts, video_evidence, wake_evidence
from report import TILE, check_epoch_non_overlapping, e1_ok, finite, report, tile_ok


def sysctl(key):
    r = subprocess.run(["sysctl", "-n", "debug." + key], text=True, capture_output=True)
    return r.stdout.strip() if not r.returncode else None


def live(quick=False):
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
        age_ms=oldest_age_ms(raw),
        system_cts=collect_system_cts(quick, include_compute=not quick, include_video=True),
    )


def independent(stats):
    if len(stats) != 3 or len({r["run_id"].strip() for r in stats}) != 3:
        return False
    ok, _ = check_epoch_non_overlapping(stats)
    return ok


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


def _failed_row(row):
    return isinstance(row, dict) and (
        row.get("evidence_mode") == "failed" or row.get("status") == "failed"
    )


def _valid_text(value):
    return isinstance(value, str) and bool(value.strip())


def _device_names(row):
    vals = row.get("values")
    return isinstance(vals, list) and bool(vals) and all(map(_valid_text, vals))


def _valid_usb_c(row):
    count = row.get("port_count")
    if (not _device_names(row) or type(count) is not int or count != len(row["values"])
            or len(set(row["values"])) != count):
        return False
    if "ports" not in row:
        return True
    ports = row["ports"]
    return (isinstance(ports, list) and len(ports) == count
            and all(isinstance(p, dict) and p.get("name") == name
                    and type(p.get("connector_type")) is int and p["connector_type"] in (8, 9, 10)
                    for p, name in zip(ports, row["values"])))


def _valid_bluetooth(row):
    return (_device_names(row) and all(s == "attrib_on" for s in row["values"])
            and row.get("power_on", True) is True)


def _smart_status(device):
    status = device.get("smart_status") if isinstance(device, dict) else None
    return status.strip().casefold() if isinstance(status, str) else ""


def _nvme_health(row):
    if not isinstance(row, dict):
        return "UNVERIFIED"
    devices = row.get("values")
    devices = devices if isinstance(devices, list) else []
    if any(_smart_status(d).startswith(("fail", "fatal", "error", "critical")) for d in (row, *devices)):
        return "FAIL"
    if not devices or not all(isinstance(d, dict) and _valid_text(d.get("device_model"))
                              and _smart_status(d) in ("verified", "passed", "ok")
                              and d.get("smart_capable", True) is True for d in devices):
        return "UNVERIFIED"
    return "PASS"


def _gaps(row):
    gaps = row.get("cts_v_required") if isinstance(row, dict) else None
    if gaps is None:
        return []
    return list(gaps) if isinstance(gaps, list) else [str(gaps)]


def _check_compute(row):
    if not (row.get("device") and row.get("status") == "observed" and all(
            isinstance(row.get(k), dict) and row[k].get("status") == "observed"
            and finite(row[k].get("ms")) and row[k]["ms"] > 0 for k in ("matrix", "blur", "vision"))):
        return verdict("FAIL", "invalid compute measurements")
    m, b, v = row["matrix"], row["blur"], row["vision"]
    if "control_distance" not in v:
        return verdict("UNVERIFIED", "missing changed-image Vision control")
    if (all(finite(r.get(k)) for r, k in ((m, "max_abs_error"), (b, "peak"), (b, "neighbor"),
            (b, "sum"), (v, "dimensions"), (v, "distance"), (v, "rectangles")))
            and 0 <= m["max_abs_error"] <= 1e-4 and 20 <= b["peak"] <= 65
            and 0 < b["neighbor"] < b["peak"] and 200 <= b["sum"] <= 300
            and v["dimensions"] >= 128 and v["rectangles"] >= 1 and 0 <= v["distance"] <= 1e-4
            and finite(v.get("control_distance")) and v["control_distance"] > 1e-4):
        return verdict("PASS", "MPS and Vision observed")
    return verdict("FAIL", "invalid compute measurements")


def _check_video(row):
    mode, reason = video_evidence(row)
    return verdict({"observed_auto": "PASS", "failed": "FAIL", "unverified": "UNVERIFIED"}[mode], reason)


def _check_sub(row, group_gaps, validator, pass_reason, fail_reason):
    if not isinstance(row, dict):
        return dict(**verdict("UNVERIFIED", "missing automated probe evidence"), evidence_mode="unverified")
    mode = row.get("evidence_mode")
    sub_gaps = _gaps(row)
    if _failed_row(row):
        return dict(**verdict("FAIL", row.get("reason") or fail_reason), evidence_mode="failed")
    if mode != "observed_auto":
        return dict(**verdict("UNVERIFIED", row.get("reason") or f"evidence_mode={mode or 'missing'}"),
                    evidence_mode=mode or "unverified")
    if group_gaps or sub_gaps:
        all_gaps = [*group_gaps, *sub_gaps]
        return dict(**verdict("UNVERIFIED", "cts_v_required: " + ", ".join(map(str, all_gaps))),
                    evidence_mode=mode)
    if validator(row):
        return dict(**verdict("PASS", pass_reason), evidence_mode=mode)
    return dict(**verdict("FAIL", fail_reason), evidence_mode="failed")


def _valid_wifi(net, row):
    vals = row.get("values")
    if not isinstance(vals, list) or len(vals) != 1 or not isinstance(vals[0], dict):
        return False
    entry = vals[0]
    rate = row.get("rate_mbps")
    rssi = net.get("default_rssi")
    if not isinstance(rssi, dict) or rssi.get("evidence_mode") != "observed_auto" or _gaps(rssi):
        return False
    dbm = rssi.get("dbm")
    return (row.get("power_on") is True and row.get("connected") is True
            and entry.get("status") == "spairport_status_connected"
            and entry.get("power_on", True) is True and entry.get("connected", True) is True
            and finite(rate) and rate > 0 and finite(entry.get("rate_mbps")) and entry["rate_mbps"] == rate
            and type(dbm) is int and -127 <= dbm < 0
            and all(obj.get("rssi_dbm", dbm) == dbm for obj in (row, entry)))


def _valid_gestures(row):
    if not _device_names(row):
        return False
    if any(k in row for k in ("reports", "rejected", "effective_hz", "report_id", "gap_count",
                              "p50_us", "p95_us", "p99_us", "max_us", "gap_threshold_us")):
        return (row.get("status", "observed") == "observed"
                and type(row.get("reports")) is int and row["reports"] >= 3
                and finite(row.get("effective_hz")) and row["effective_hz"] > 0
                and type(row.get("rejected")) is int and row["rejected"] == 0)
    return (row.get("mt_hid_device") is True
            and type(row.get("report_rate_hz")) is int and row["report_rate_hz"] > 0
            and row.get("four_finger_gestures") is True)


def _valid_camera(row):
    return (_device_names(row)
            and type(row.get("frames_captured")) is int and row["frames_captured"] >= 1)


def _check_wake(row, gaps):
    if not isinstance(row, dict):
        return dict(**verdict("UNVERIFIED", "missing S0ix evidence"), evidence_mode="unverified")
    mode, reason = wake_evidence(row)
    if _failed_row(row) or mode == "failed":
        return dict(**verdict("FAIL", reason if mode == "failed" else "wake probe failed"), evidence_mode="failed")
    if mode != "observed_auto":
        return dict(**verdict("UNVERIFIED", reason), evidence_mode="unverified")
    if row.get("evidence_mode") != "observed_auto" or gaps or _gaps(row):
        return dict(**verdict("UNVERIFIED", "missing automated S0ix verification"), evidence_mode="unverified")
    return dict(**verdict("PASS", reason), evidence_mode=mode)


def _valid_power_domains(row):
    domains = row.get("domains")
    if not isinstance(domains, dict):
        return False
    if not all(isinstance(domains.get(k), dict) and domains[k].get("status") == "valid"
               and domain_status(k, domains[k].get("state"), domains[k].get("age_ms"),
                                 domains[k].get("value")) == "valid" for k in SMC_DOMAINS):
        return False
    batt = row.get("battery")
    if batt is not None:
        if not isinstance(batt, dict) or batt.get("evidence_mode") != "observed_auto" or not _valid_text(batt.get("state")):
            return False
    return True


def cts_capability_checks(cts):
    """Derive per-capability verdicts strictly from structured system_cts probes."""
    if not isinstance(cts, dict):
        return {}
    caps = {}

    comp = cts.get("compute")
    if isinstance(comp, dict):
        gaps = _gaps(comp)
        mode = comp.get("evidence_mode")
        if _failed_row(comp) or any(_failed_row(v) for v in comp.values()):
            res = dict(**verdict("FAIL", comp.get("reason") or "compute probe failed"), evidence_mode="failed")
        elif mode == "observed_auto" and not gaps:
            v = _check_compute(comp)
            res = dict(**v, evidence_mode={"PASS": mode, "FAIL": "failed", "UNVERIFIED": "unverified"}[v["status"]])
        else:
            res = dict(**verdict("UNVERIFIED", comp.get("reason") or "missing compute measurements"),
                       evidence_mode=mode or "unverified")
        caps["mps"] = caps["vision"] = res

    vid = cts.get("video")
    if isinstance(vid, dict):
        gaps = _gaps(vid)
        mode = vid.get("evidence_mode")
        if _failed_row(vid):
            res = dict(**verdict("FAIL", vid.get("reason") or "VideoToolbox probe failed"), evidence_mode="failed")
        elif mode == "observed_auto" and not gaps:
            v = _check_video(vid)
            res = dict(**v, evidence_mode={"PASS": mode, "FAIL": "failed", "UNVERIFIED": "unverified"}[v["status"]])
        else:
            res = dict(**verdict("UNVERIFIED", vid.get("reason") or "missing VideoToolbox measurements"),
                       evidence_mode=mode or "unverified")
        caps["vt_encode"] = caps["vt_decode"] = caps["cold_start"] = res
        # No decoder call happens when the encoder cannot be created.
        direct = vid.get("direct")
        if isinstance(direct, dict) and direct.get("osstatus") == -12908:
            pair = vid.get("decoder_only")
            dec = pair.get("direct") if isinstance(pair, dict) else None
            ctrl = pair.get("metal-first") if isinstance(pair, dict) else None
            if (isinstance(dec, dict) and dec.get("bootstrap") == "direct" and dec.get("osstatus") == -12906
                    and isinstance(ctrl, dict) and ctrl.get("bootstrap") == "metal-first"
                    and ctrl.get("hardware_decode") is True and ctrl.get("frames") == 1
                    and ctrl.get("status") == "observed"):
                caps["vt_decode"] = dict(**verdict("FAIL", "direct H.264 decoder unavailable (OSStatus -12906)"),
                                         evidence_mode="failed")
            else:
                caps["vt_decode"] = dict(**verdict("UNVERIFIED", "encoder failed before the decode round trip"),
                                         evidence_mode="unverified")

    st = cts.get("storage")
    if isinstance(st, dict):
        gaps = _gaps(st)
        nvme_row = st.get("nvme")
        io_ok = (st.get("evidence_mode") == "observed_auto" and not gaps
                 and all(finite(st.get(k)) and st[k] > 0 for k in
                         ("write_mib_s", "read_mib_s", "random_4k_p99_us", "samples")))
        health = _nvme_health(nvme_row)
        if health == "FAIL":
            caps["nvme"] = dict(**verdict("FAIL", "NVMe SMART failure"), evidence_mode="failed")
        elif _failed_row(st) or _failed_row(nvme_row):
            caps["nvme"] = dict(**verdict("FAIL", st.get("reason") or "storage probe failed"), evidence_mode="failed")
        elif st.get("evidence_mode") == "observed_auto" and not gaps and not io_ok:
            caps["nvme"] = dict(**verdict("FAIL", "invalid storage measurements"), evidence_mode="failed")
        elif (io_ok and health == "PASS" and nvme_row.get("evidence_mode") == "observed_auto"
              and not _gaps(nvme_row)):
            caps["nvme"] = dict(**verdict("PASS", "NVMe I/O and healthy device observed"),
                                evidence_mode="observed_auto")
        elif io_ok:
            caps["nvme"] = dict(**verdict("UNVERIFIED", "missing automated NVMe identity or SMART verification"),
                                evidence_mode="unverified")
        else:
            caps["nvme"] = dict(**verdict("UNVERIFIED", st.get("reason") or "missing storage measurements"),
                                evidence_mode=st.get("evidence_mode") or "unverified")

    net = cts.get("network")
    if isinstance(net, dict):
        gaps = _gaps(net)
        if _failed_row(net):
            fail = dict(**verdict("FAIL", net.get("reason") or "network probe failed"), evidence_mode="failed")
            caps["wifi"] = caps["bluetooth"] = fail
        else:
            wifi_row = net.get("wifi")
            rssi_row = net.get("default_rssi")
            if _failed_row(rssi_row):
                caps["wifi"] = dict(**verdict("FAIL", rssi_row.get("reason") or "Wi-Fi RSSI failed"),
                                    evidence_mode="failed")
            elif isinstance(wifi_row, dict) and wifi_row.get("evidence_mode") == "observed_auto" and not gaps and not _gaps(wifi_row):
                if not isinstance(rssi_row, dict) or rssi_row.get("evidence_mode") != "observed_auto":
                    caps["wifi"] = dict(**verdict("UNVERIFIED", "missing live Wi-Fi RSSI"),
                                        evidence_mode=(rssi_row.get("evidence_mode") if isinstance(rssi_row, dict) else "unverified"))
                else:
                    caps["wifi"] = _check_sub(wifi_row, gaps, lambda r: _valid_wifi(net, r),
                                              "Wi-Fi link and RSSI observed", "invalid Wi-Fi measurements")
            else:
                caps["wifi"] = _check_sub(wifi_row, gaps, lambda r: _valid_wifi(net, r),
                                          "Wi-Fi link and RSSI observed", "invalid Wi-Fi measurements")
            caps["bluetooth"] = _check_sub(net.get("bluetooth"), gaps, _valid_bluetooth,
                                           "Bluetooth controller observed", "invalid Bluetooth probe")

    periph = cts.get("peripherals")
    if isinstance(periph, dict):
        gaps = _gaps(periph)
        if _failed_row(periph):
            fail = dict(**verdict("FAIL", periph.get("reason") or "peripherals probe failed"), evidence_mode="failed")
            for k in ("gestures", "keyboard", "camera", "usb_c", "thunderbolt"):
                caps[k] = fail
        else:
            gest_row = periph["gestures"] if "gestures" in periph else periph.get("trackpad")
            caps["gestures"] = _check_sub(gest_row, gaps, _valid_gestures,
                                          "multitouch trackpad gestures observed", "invalid gesture telemetry")
            caps["keyboard"] = _check_sub(periph.get("keyboard"), gaps, _device_names,
                                          "keyboard HID observed", "invalid keyboard probe")
            caps["camera"] = _check_sub(periph.get("camera"), gaps, _valid_camera,
                                        "camera capture observed", "invalid camera measurements")
            caps["usb_c"] = _check_sub(periph.get("usb_c"), gaps, _valid_usb_c,
                                       "USB-C ports observed", "invalid USB-C probe")
            caps["thunderbolt"] = _check_sub(periph.get("thunderbolt"), gaps, _device_names,
                                             "Thunderbolt observed", "invalid Thunderbolt probe")

    pt = cts.get("power_thermal")
    if isinstance(pt, dict):
        gaps = _gaps(pt)
        mode = pt.get("evidence_mode")
        if _failed_row(pt) or _failed_row(pt.get("battery")):
            fail = dict(**verdict("FAIL", pt.get("reason") or "power/thermal probe failed"), evidence_mode="failed")
            caps["idle"] = caps["thermal"] = fail
        elif mode == "observed_auto" and not gaps:
            if _valid_power_domains(pt):
                ok = dict(**verdict("PASS", "SMC power and thermal domains observed"), evidence_mode=mode)
                caps["idle"] = caps["thermal"] = ok
            else:
                fail = dict(**verdict("FAIL", "invalid power/thermal domain measurements"), evidence_mode="failed")
                caps["idle"] = caps["thermal"] = fail
        else:
            unv = dict(**verdict("UNVERIFIED", pt.get("reason") or "missing power/thermal verification"),
                       evidence_mode=mode or "unverified")
            caps["idle"] = caps["thermal"] = unv
        if _failed_row(pt):
            caps["wake"] = dict(**verdict("FAIL", pt.get("reason") or "power/thermal probe failed"),
                                evidence_mode="failed")
        else:
            caps["wake"] = _check_wake(pt.get("wake"), gaps)

    return caps


def cts_checks(cts):
    checks = {}
    caps = cts_capability_checks(cts)
    group_caps = {
        "network": ("wifi", "bluetooth"),
        "peripherals": ("gestures", "keyboard", "camera", "usb_c", "thunderbolt"),
        "power_thermal": ("idle", "thermal", "wake"),
    }
    for key in ("compute", "video", "storage", "network", "peripherals", "power_thermal"):
        row = cts.get(key) if isinstance(cts, dict) else None
        if not isinstance(row, dict):
            if isinstance(cts, dict) and key in cts:
                checks[key] = dict(**verdict("UNVERIFIED", "invalid probe"), evidence_mode="unverified")
            continue
        mode = row.get("evidence_mode")
        gaps = _gaps(row)
        state, reason = "UNVERIFIED", "missing measurements or physical verification"
        if _failed_row(row) or any(_failed_row(v) for v in row.values()):
            state, reason = "FAIL", row.get("reason") or "probe failed"
        elif mode == "observed_auto" and not gaps:
            if key == "compute":
                res = _check_compute(row)
                state, reason = res["status"], res["reason"]
            elif key == "video":
                res = _check_video(row)
                state, reason = res["status"], res["reason"]
            elif key == "storage":
                state, reason = caps["nvme"]["status"], caps["nvme"]["reason"]
            elif key in group_caps:
                sub = combine({k: caps[k] for k in group_caps[key] if k in caps})
                state, reason = sub["status"], sub["reason"]
        checks[key] = dict(**verdict(state, reason), evidence_mode=mode, cts_v_required=gaps)
    return checks


def _metadata_error(e):
    pending = [e]
    while pending:
        obj = pending.pop()
        if isinstance(obj, dict):
            for key in ("evidence_mode", "reason"):
                if key in obj and not isinstance(obj[key], str):
                    return f"expected string for {key}"
            pending.extend(obj.values())
        elif isinstance(obj, list):
            pending.extend(obj)


def _capture_gap(data):
    """Threshold replay is valid for fixtures. Physical acceptance is a separate claim."""
    pending = [data]
    while pending:
        row = pending.pop()
        if isinstance(row, list):
            pending.extend(row)
        if not isinstance(row, dict):
            continue
        for flag in ("synthetic", "quick"):
            if row.get(flag, False) is not False:
                return f"{flag} measurements cannot establish physical parity"
        pending.extend(row.values())
    ref = data.get("apple")
    if not isinstance(ref, dict):
        return "missing physical reference"
    # Model names are configurable on the target. Check both captures instead
    # of recognizing specific examples by their names or protocol strings.
    for key, kind in (("native", "apple-physical"), ("local", "matebook")):
        side = ref.get(key)
        if not isinstance(side, dict) or side.get("kind") != kind:
            return f"missing {key} machine kind"
        if str(side.get("hypervisor")) != "0":
            return f"unverified {key} virtualization state"
        model = side.get("model")
        if not isinstance(model, str) or not model.strip() or "virtual" in model.lower():
            return f"missing or virtual {key} model"
        if key == "native" and model != ref.get("model"):
            return "Apple reference model mismatch"
        if not side.get("build") or side["build"] != ref.get("build"):
            return f"missing or unmatched {key} OS build"
    return None


def evaluate(e):
    error = _metadata_error(e)
    if error:
        return dict(signoff=False, apple_verified=False, contract_passed=False,
                    apple_contract_passed=False, contract_status="INCOMPARABLE",
                    error=error, **verdict("INCOMPARABLE", error))
    observed = cts_checks(e.get("system_cts"))
    cap_observed = cts_capability_checks(e.get("system_cts"))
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

    def automated(*keys):
        result = {}
        for k in keys:
            raw_val = e.get(k)
            if raw_val is False:
                result[k] = verdict("FAIL", "explicitly failed")
                modes[k] = "declared_boolean_failed"
                continue
            if k in cap_observed:
                row = cap_observed[k]
                if row["status"] == "PASS":
                    result[k] = verdict("PASS", row["reason"])
                    modes[k] = row.get("evidence_mode") or "observed_auto"
                elif row["status"] == "FAIL":
                    result[k] = verdict("FAIL", row["reason"])
                    modes[k] = "failed"
                else:
                    suffix = "; manual boolean cannot satisfy signoff" if raw_val is True else ""
                    result[k] = verdict("UNVERIFIED", row["reason"] + suffix)
                    modes[k] = "declared_boolean_rejected" if raw_val is True else (row.get("evidence_mode") or "unverified")
            elif raw_val is True:
                result[k] = verdict("UNVERIFIED", "manual boolean cannot satisfy signoff; automated evidence required")
                modes[k] = "declared_boolean_rejected"
            elif raw_val is not None:
                result[k] = verdict("FAIL", "invalid value; automated evidence required")
                modes[k] = "invalid"
            else:
                result[k] = verdict("UNVERIFIED", "missing automated collector evidence")
                modes[k] = "unverified"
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
    io = {**ranges(age_ms=(0, MAX_AGE_MS)), **positive("cycles"),
          **zero("overloads", "late", "io_errors"),
          "smc_valid": check(e.get("smc_valid", True) is True, "invalid SMC flag")}
    for key, domain in domains.items():
        if domain["status"] != "valid":
            state = "FAIL" if domain["status"] == "failed" else "UNVERIFIED"
            reason = domain["state"] or domain["status"]
            if reason == "valid":
                reason = f"age {domain['age_ms']} ms exceeds {MAX_AGE_MS} ms" if (
                    domain["age_ms"] is not None and domain["age_ms"] > MAX_AGE_MS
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
                                      **automated("mps", "vision", "vt_encode", "vt_decode", "cold_start"))),
        "cpu": layers["scheduler"],
        "input_audio": combine(dict(io=layers["io"], **automated("gestures", "keyboard", "camera"))),
        "network_storage": combine(automated("wifi", "bluetooth", "nvme", "usb_c", "thunderbolt")),
        "power": combine(automated("idle", "thermal", "wake")),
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
        "compute": ("compute_media",), "video": ("compute_media",),
        "storage": ("network_storage",), "network": ("network_storage",),
        "peripherals": ("input_audio", "network_storage"),
        "power_thermal": ("power",), "mixed_criticality": ("cpu", "input_audio"),
        "system_cts": tuple(standards),
    }.items():
        if key in observed:
            for group in groups:
                standards[group] = combine({group: standards[group], key: observed[key]})
    apple = parity_checks(e.get("apple"))
    apple_summary = combine(apple)
    checks = dict(layers=layers, standards=standards, apple=apple)
    if observed:
        checks["probes"] = observed
    overall = combine({"local": combine(standards), "apple": apple_summary})
    contract = overall["status"]
    capture_gap = _capture_gap(e)
    if capture_gap and contract == "PASS":
        overall = verdict("UNVERIFIED", capture_gap)
    flags = {group: {k: v["status"] == "PASS" for k, v in rows.items()}
             for group, rows in checks.items()}
    mode_values = set(modes.values())
    if "declared_boolean_rejected" in mode_values or "declared_boolean_failed" in mode_values:
        summary_mode = "declared_boolean_rejected"
    elif observed and mode_values == {"observed_auto"}:
        summary_mode = "structured"
    elif observed:
        summary_mode = "structured_partial"
    else:
        summary_mode = "unverified"
    return dict(**flags, checks=checks, **overall, signoff=overall["status"] == "PASS",
                contract_status=contract, contract_passed=contract == "PASS", capture_gap=capture_gap,
                apple_contract_passed=apple_summary["status"] == "PASS",
                apple_verified=not capture_gap and apple_summary["status"] == "PASS",
                evidence_mode=summary_mode,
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
        data = json.loads(args.evidence.read_text()) if args.evidence else live(quick=args.quick)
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
