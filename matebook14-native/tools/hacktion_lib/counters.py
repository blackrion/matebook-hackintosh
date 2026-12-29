"""Compact real-runtime kernel/hardware counter snapshot (`./hacktion counters`).

Aggregates the six high-signal runtime counter groups (120 Hz presentation,
Display 14 color/power, IntelXe sync/blocking, FLMH C-state/power, hybrid
scheduling & Wi-Fi/sleep) in a single <0.3s read-only pass, with optional
`--json`, `--save`, and `--diff` support for token-efficient verification.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
from typing import Any

from sysutil import parse_sysctl_batch_output
from .paths import ROOT, _guard_output_path, _resolve_caller_path

_COUNTER_SYSCTL_KEYS: tuple[str, ...] = (
    "kern.bootsessionuuid",
    "kern.boottime",
    "debug.nmxaccel_vbl_due",
    "debug.nmxaccel_vbl_miss",
    "debug.nmxaccel_vbl_nophase",
    "debug.nmxaccel_vbl_unknown",
    "debug.nmxaccel_present_deadline",
    "debug.nmxaccel_depth",
    "debug.nmxaccel_depth_stats",
    "debug.intelxefb_frame_trace_summary",
    "debug.nmxaccel_present_window",
    "debug.nmxaccel_producer_summary",
    "debug.nmxaccel_color_unhandled",
    "debug.nmxaccel_color_stats",
    "debug.intelxefb_panel_snapshot",
    "debug.intelxefb_psr_stats",
    "debug.intelxe.stats",
    "debug.intelxe.waitlat_stats",
    "debug.intelxe.tlb_inring",
    "debug.intelxe.bind_async",
    "debug.intelxe.irq_wake",
    "debug.flmhpm.cstate_info",
    "debug.flmhpm.smc",
    "debug.flmhpm.calls",
    "debug.flmhpm.rescaled",
    "debug.hc_boost",
    "debug.hc_stat",
)


def _int_or_none(val: str | None) -> int | None:
    if val is None or val == "":
        return None
    try:
        return int(val.strip())
    except ValueError:
        return None


def _re_int(pattern: str, text: str) -> int | None:
    m = re.search(pattern, text)
    return int(m.group(1)) if m else None


def _re_str(pattern: str, text: str) -> str | None:
    m = re.search(pattern, text)
    return m.group(1) if m else None


_STEADY_FIELDS = ("pending", "ready", "phase_miss", "nophase_miss")
_DEPTH_COUNTERS = ("promotions", "demotions", "grants", "reuse_waits", "reuse_timeouts", "boost_qualified")


def _display_rates(row: dict[str, Any]) -> dict[str, Any]:
    """Use the same denominators for cumulative and interval samples."""
    pending, ready, phase, other = (row["steady_" + k] for k in _STEADY_FIELDS)
    # native_mac_gate counts all steady presents. Readiness is independent of phase.
    total = pending + ready if type(pending) is int and type(ready) is int else None
    misses = phase + other if type(phase) is int and type(other) is int else None
    due, nophase = row.get("vbl_due"), row.get("vbl_nophase")
    checked = due + nophase if type(due) is int and type(nophase) is int else None
    # A due and its completion can straddle a window. Keep raw counts and
    # flag inconsistent pairs before rounding, even when they round to 100%.
    pairs = {
        "vbl_miss_pct": (row["vbl_miss"], checked),  # Unknown deadlines are not checked.
        "vbl_nophase_pct": (row["vbl_nophase"], row["vbl_total"]),
        "steady_phase_miss_pct": (phase, total),
        "steady_miss_pct": (misses, total),
    }
    rates = dict(vbl_checked=checked, steady_total=total, steady_phase_known=None)
    skew = []
    for key, (count, base) in pairs.items():
        rates[key] = None
        if type(count) is int and type(base) is int:
            if not 0 <= count <= base:
                skew.append(key)
            elif base:
                rates[key] = round(count * 100.0 / base, 2)
    if skew:
        rates["counter_window_skew"] = skew
    return rates


def parse_counters(
    sysctls: dict[str, str],
    pmset_text: str = "",
    wdutil_text: str = "",
) -> dict[str, Any]:
    """Pure parser converting raw sysctl/pmset/wdutil text into compact counters."""
    timing = {k: _int_or_none(sysctls.get("debug.nmxaccel_" + k))
              for k in ("vbl_due", "vbl_miss", "vbl_nophase", "vbl_unknown")}
    due = timing["vbl_due"]
    timing["vbl_total"] = (due + (timing["vbl_nophase"] or 0) + (timing["vbl_unknown"] or 0)
                           if due is not None else None)
    deadline = sysctls.get("debug.nmxaccel_present_deadline", "")
    steady = _re_str(r"(?m)^steady\b(.*)$", deadline) or ""
    timing.update({"steady_" + k: _re_int(rf"\b{k}=(\d+)(?=\s|$)", steady)
                   for k in _STEADY_FIELDS})
    pw = sysctls.get("debug.nmxaccel_present_window", "")
    ps = sysctls.get("debug.nmxaccel_producer_summary", "")
    depth = sysctls.get("debug.nmxaccel_depth_stats", "")
    trace = sysctls.get("debug.intelxefb_frame_trace_summary", "")
    cstats = sysctls.get("debug.nmxaccel_color_stats", "")
    panel = sysctls.get("debug.intelxefb_panel_snapshot", "")
    psr = sysctls.get("debug.intelxefb_psr_stats", "")
    xe = sysctls.get("debug.intelxe.stats", "")
    dispatch = sysctls.get("debug.intelxe.waitlat_stats", "")
    cs = sysctls.get("debug.flmhpm.cstate_info", "")
    smc = sysctls.get("debug.flmhpm.smc", "")
    hc = sysctls.get("debug.hc_stat", "")

    pc_keys = ("pc2", "pc3", "pc6", "pc7", "pc8", "pc9", "pc10")
    pc_vals = {k: _re_int(rf"\b{k}=(\d+)(?=\s|$)", cs) for k in pc_keys}
    deep = [pc_vals[k] for k in pc_keys[1:]]
    deep_pc_nonzero = True if any(deep) else None if None in deep else False

    bg_m = re.search(r"bg E/P\s+(\d+)/(\d+)", hc)
    fg_m = re.search(r"fg P/E\s+(\d+)/(\d+)", hc)

    sleep_disabled = _re_int(r"SleepDisabled\s+(\d+)", pmset_text)
    wifi_tx_m = re.search(r"Tx Rate\s*:\s*([0-9.]+)\s*Mbps", wdutil_text)
    wifi_tx = float(wifi_tx_m.group(1)) if wifi_tx_m else None
    wifi_nss = _re_int(r"\bNSS\s*:\s*(\d+)", wdutil_text)
    wifi_mcs = _re_int(r"MCS Index\s*:\s*(\d+)", wdutil_text)
    wifi_ch = _re_str(r"(?m)^\s*Channel\s*:\s*(\S+)", wdutil_text)

    return {
        "boot_session_uuid": sysctls.get("kern.bootsessionuuid") or None,
        "display_120hz": {
            **timing,
            **_display_rates(timing),
            "depth": _int_or_none(sysctls.get("debug.nmxaccel_depth")),
            "effective_depth": _re_int(r"\bdepth=(\d+)", depth),
            "two_surfaces": _re_int(r"\btwo_surfaces=(\d+)", depth),
            **{k: _re_int(rf"\b{k}=(\d+)\b", depth) for k in _DEPTH_COUNTERS},
            **{k: _re_int(rf"\b{k}=(\d+)", trace) for k in ("pipe", "epoch", "scan_n", "flip_n")},
            "mark_p50_us": _re_int(r"mark n \d+ p50 (\d+)", pw),
            "mark_p99_us": _re_int(r"mark n \d+ p50 \d+ p95 \d+ p99 (\d+)", pw),
            "settled_after_deadline": _re_int(r"settled_after_deadline=(\d+)", ps),
            "paired": _re_int(r"paired=(\d+)", ps),
        },
        "color_panel": {
            "bpc": _re_int(r"\bbpc=(\d+)", panel),
            "dither": _re_int(r"\bdither=(\d+)", panel),
            "plane10": _re_int(r"\bplane10=(\d+)", panel),
            "bpc10_active": _re_int(r"\bbpc10_active=(\d+)", panel),
            "bpc10_reason": _re_str(r"\bbpc10_reason=([^\s]+)", panel),
            "color_unhandled": _int_or_none(sysctls.get("debug.nmxaccel_color_unhandled")),
            **{k: _re_int(rf"\b{k}=(\d+)", cstats) for k in _COLOR_FIELDS},
            "dmc_ver": _re_str(r"\bdmc_ver=([^\s]+)", panel),
            "psr_enabled": _re_int(r"\benabled=(\d+)", psr),
            "psr2_ready": _re_int(r"\bpsr2_ready=(\d+)", psr),
            "fbc": _re_int(r"\bfbc=(\d+)", panel),
        },
        "gpu_sync": {
            "fallback_wakeups": _re_int(r"fallback wakeups (\d+)", xe),
            "missed_irq": _re_int(r"missed interrupt\) (\d+)", xe),
            "tlb_roundtrips": _re_int(r"TLB round trips (\d+)", xe),
            "tlb_mean_us": _re_int(r"TLB round trips \d+ \(mean (\d+) us", xe),
            "worker_execs": _re_int(r"EXECs to the worker for in-fences (\d+)", xe),
            "ufence_execs": _re_int(r"user fences: execs (\d+)", xe),
            "tlb_inring": _int_or_none(sysctls.get("debug.intelxe.tlb_inring")),
            "bind_async": _int_or_none(sysctls.get("debug.intelxe.bind_async")),
            "irq_wake": _int_or_none(sysctls.get("debug.intelxe.irq_wake")),
            "surface_fences_attached": _re_int(r"surface fences: attached (\d+)", xe),
            "watchdog_bans": _re_int(r"bans \d+ \(watchdog (\d+)\)", xe),
            "last_ban": _re_str(r"(?m)^last_ban:\s+(.+)$", xe),
            "dispatch_faults": _re_str(r"\bmtl_dispatch 1 faults (0x[0-9a-fA-F]+)", dispatch),
        },
        "power_cstate": {
            "cpu": _re_int(r"\bcpu=(\d+)", cs),
            "e2_lim": _re_int(r"lim=(\d+)", cs),
            **pc_vals,
            "deep_pc_nonzero": deep_pc_nonzero,
            "cc6": _re_int(r"\bcc6=(\d+)", cs),
            "cc7": _re_int(r"\bcc7=(\d+)", cs),
            "p_pkg_mw": _re_int(r"\bp_pkg=(\d+)mW", smc),
            "p_ia_mw": _re_int(r"\bp_ia=(\d+)mW", smc),
            "p_gt_mw": _re_int(r"\bp_gt=(\d+)mW", smc),
            "pkg_temp_c": _re_int(r"\bpkg_temp=(\d+)", smc),
            "fan0_rpm": _re_int(r"\bfan0=(\d+)", smc),
            "fan1_rpm": _re_int(r"\bfan1=(\d+)", smc),
            "flmh_calls": _int_or_none(sysctls.get("debug.flmhpm.calls")),
            "flmh_rescaled": _int_or_none(sysctls.get("debug.flmhpm.rescaled")),
        },
        "sched_io": {
            "hc_boost": _int_or_none(sysctls.get("debug.hc_boost")),
            "bg_e": int(bg_m.group(1)) if bg_m else None,
            "bg_p": int(bg_m.group(2)) if bg_m else None,
            "fg_p": int(fg_m.group(1)) if fg_m else None,
            "fg_e": int(fg_m.group(2)) if fg_m else None,
            "sleep_disabled": sleep_disabled,
            "idle_sleep_minutes": _re_int(r"(?m)^\s*sleep\s+(\d+)\b", pmset_text),
            "display_sleep_minutes": _re_int(r"(?m)^\s*displaysleep\s+(\d+)\b", pmset_text),
            "wifi_tx_mbps": wifi_tx,
            "wifi_nss": wifi_nss,
            "wifi_mcs": wifi_mcs,
            "wifi_channel": wifi_ch,
        },
    }


_COLOR_FIELDS = ("plane_gamma", "plane_gamma_id", "plane_gamma_ok", "degamma_ok", "plane_gamma_fail")
_CUMULATIVE_FIELDS: dict[str, tuple[str, ...]] = {
    "display_120hz": ("vbl_due", "vbl_miss", "vbl_nophase", "vbl_unknown", "vbl_total", "scan_n", "flip_n",
                      *_DEPTH_COUNTERS, *("steady_" + k for k in _STEADY_FIELDS)),
    "color_panel": ("color_unhandled", *_COLOR_FIELDS),
    "gpu_sync": ("fallback_wakeups", "missed_irq", "watchdog_bans", "tlb_roundtrips", "worker_execs", "ufence_execs", "surface_fences_attached"),
    "power_cstate": ("pc2", "pc3", "pc6", "pc7", "pc8", "pc9", "pc10", "cc6", "cc7", "flmh_calls", "flmh_rescaled"),
    "sched_io": ("bg_e", "bg_p", "fg_p", "fg_e"),
}


def _validate_snapshot(snapshot: dict[str, Any]) -> None:
    if not isinstance(snapshot, dict):
        raise ValueError("expected a counter snapshot object")
    session = snapshot.get("boot_session_uuid")
    if session is not None and (not isinstance(session, str) or not session.strip()):
        raise ValueError("invalid boot_session_uuid")
    has_counters = False
    for group, fields in _CUMULATIVE_FIELDS.items():
        row = snapshot.get(group, {})
        if not isinstance(row, dict):
            raise ValueError(f"expected object for {group}")
        has_counters |= any(key in row for key in fields)
        if group == "power_cstate":
            fields = (*fields, "cpu")
        for key in fields:
            value = row.get(key)
            if value is not None and (type(value) is not int or not 0 <= value < 2**64):
                raise ValueError(f"invalid counter {group}.{key}")
    if not has_counters:
        raise ValueError("missing cumulative counter fields")


def diff_counters(before: dict[str, Any], after: dict[str, Any]) -> dict[str, Any]:
    """Compute deltas for cumulative counters between two counter snapshots."""
    out: dict[str, Any] = {}
    _validate_snapshot(before)
    _validate_snapshot(after)
    old_boot, new_boot = before.get("boot_session_uuid"), after.get("boot_session_uuid")
    for group, fields in _CUMULATIVE_FIELDS.items():
        b_grp, a_grp = before.get(group, {}), after.get(group, {})
        deltas: dict[str, Any] = {}
        for f in fields:
            bv, av = b_grp.get(f), a_grp.get(f)
            if bv is None or av is None:
                deltas[f] = None
            elif old_boot != new_boot:
                deltas[f] = "reset" if old_boot and new_boot else None
            elif f in ("cc6", "cc7") and (b_grp.get("cpu") is None or b_grp["cpu"] != a_grp.get("cpu")):
                deltas[f] = None
            else:
                deltas[f] = av - bv if av >= bv else "reset"
        if group == "display_120hz":
            if any(a_grp.get(k) != b_grp.get(k) for k in ("pipe", "epoch")):
                for key in ("scan_n", "flip_n"):
                    deltas[key] = "reset"
            # A change in available buckets or a reset invalidates the aggregate.
            buckets = ("vbl_due", "vbl_nophase", "vbl_unknown")
            if any((b_grp.get(k) is None) != (a_grp.get(k) is None) for k in buckets):
                deltas["vbl_total"] = None
            elif any(deltas[k] == "reset" for k in buckets):
                deltas["vbl_total"] = "reset"
            deltas.update(_display_rates(deltas))
        out[group] = deltas
    return out


def _run_quick(cmd: list[str], timeout: float = 2.0) -> str:
    try:
        cp = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
        return cp.stdout or ""
    except (OSError, subprocess.SubprocessError):
        return ""


_DIAG_DIRS: tuple[Path, ...] = (
    Path("/Library/Logs/DiagnosticReports"),
    Path.home() / "Library/Logs/DiagnosticReports",
)


def parse_boottime_epoch(raw: str | None) -> float | None:
    if not raw:
        return None
    m = re.search(r"\bsec\s*=\s*(\d+)", raw)
    return float(int(m.group(1))) if m else None


def classify_diagnostic_name(name: str) -> str | None:
    low = name.lower()
    # .contents.panic is an attachment manifest, not another incident.
    if low.startswith("."):
        return None
    if low.endswith(".panic") or (low.startswith(("panic-full-", "panic-base-")) and low.endswith(".ips")):
        return "panic"
    if low.startswith("windowserver-") and low.endswith(".ips"):
        return "ws_ips"
    if name.endswith(".shutdownStall"):
        return "shutdown_stall"
    if name.endswith((".hang", ".spin")):
        return "hang_spin"
    if name.endswith(".cpu_resource.diag"):
        return "ws_cpu" if name.startswith("WindowServer_") else "other_cpu"
    return None


def collect_diagnostics(
    boot_epoch: float | None = None,
    *,
    now: float | None = None,
    dirs: tuple[Path, ...] = _DIAG_DIRS,
) -> dict[str, Any]:
    """Scan macOS DiagnosticReports for real hangs, spins, stalls, and panics (<5ms)."""
    now = time.time() if now is None else now
    cut_24h = now - 86400.0
    cut_7d = now - 7.0 * 86400.0
    keys = ("panic", "shutdown_stall", "hang_spin", "ws_cpu", "ws_ips", "other_cpu")
    since_boot = {k: 0 for k in keys}
    last_24h = {k: 0 for k in keys}
    last_7d = {k: 0 for k in keys}
    latest_events: list[tuple[float, str, str, float]] = []

    scanned = 0
    errors = 0
    seen: set[str] = set()
    for base in (p for root in dirs for p in (root, root / "Retired")):
        try:
            with os.scandir(base) as it:
                for entry in it:
                    if entry.name in seen or not entry.is_file(follow_symlinks=False):
                        continue
                    kind = classify_diagnostic_name(entry.name)
                    if kind is None:
                        continue
                    try:
                        mtime = entry.stat(follow_symlinks=False).st_mtime
                    except OSError:
                        errors += 1
                        continue
                    seen.add(entry.name)
                    # A report can be re-symbolicated or retired after a reboot.
                    # Use its local timestamp when available, never the move time.
                    match = re.search(r"[-_](\d{4}-\d{2}-\d{2}-\d{6})(?=[_.])", entry.name)
                    when = mtime
                    if match:
                        try:
                            when = time.mktime(time.strptime(match[1], "%Y-%m-%d-%H%M%S"))
                        except (OverflowError, ValueError):
                            pass
                    if when > now:
                        continue
                    if boot_epoch is not None and when >= boot_epoch:
                        since_boot[kind] += 1
                    if when >= cut_24h:
                        last_24h[kind] += 1
                    if when >= cut_7d:
                        last_7d[kind] += 1
                        latest_events.append((when, kind, entry.name, mtime))
                scanned += 1
        except FileNotFoundError:
            continue
        except OSError:
            errors += 1

    latest_events.sort(reverse=True)
    return {
        "boot_epoch": boot_epoch,
        "directories_scanned": scanned,
        "scan_errors": errors,
        "since_boot": since_boot,
        "last_24h": last_24h,
        "last_7d": last_7d,
        "latest": [{"kind": k, "name": n, "event_epoch": t, "mtime": round(m, 1)}
                   for t, k, n, m in latest_events[:5]],
    }


def collect_counters() -> dict[str, Any]:
    t0 = time.monotonic()
    raw = _run_quick(["sysctl", "-i", *_COUNTER_SYSCTL_KEYS], timeout=4.0)
    sysctls = {k: "" for k in _COUNTER_SYSCTL_KEYS}
    sysctls.update(parse_sysctl_batch_output(raw, _COUNTER_SYSCTL_KEYS))
    pmset_text = _run_quick(["pmset", "-g"], timeout=2.0)
    # Non-interactive sudo -n wdutil info (~190ms) avoids 20s system_profiler stall; silently omitted if unavailable.
    wdutil_text = _run_quick(["sudo", "-n", "wdutil", "info"], timeout=2.0)
    data = parse_counters(sysctls, pmset_text=pmset_text, wdutil_text=wdutil_text)
    gpu = data["gpu_sync"]
    if gpu["watchdog_bans"] and not gpu["last_ban"]:
        # Older builds retain the queue class and reason only in the GuC log.
        # Do not copy unrelated kernel logs into field reports.
        events = _run_quick(["sudo", "-n", "sysctl", "-n", "debug.intelxe.g2h"])
        bans = [line for line in events.splitlines()
                if line.startswith("job timeout: queue guc_id ") and ": banned" in line]
        if bans:
            gpu["last_ban"] = bans[-1]
    boot_epoch = parse_boottime_epoch(sysctls.get("kern.boottime"))
    data["diagnostics"] = collect_diagnostics(boot_epoch)
    data["elapsed_ms"] = round((time.monotonic() - t0) * 1000.0, 1)
    return data


def _format_timing(row: dict[str, Any]) -> str:
    def percent(key):
        value = row.get(key)
        return f"{value}%" if type(value) in (float, int) and 0 <= value <= 100 else "n/a"

    total = row.get("vbl_checked")
    text = f"vbl_miss={row.get('vbl_miss', 'n/a')}/{total if total is not None else 'n/a'} ({percent('vbl_miss_pct')}"
    if row.get("vbl_nophase") is not None:
        text += f", nophase={percent('vbl_nophase_pct')}"
    text += ")"
    if row.get("vbl_unknown") != 0:
        text += f" unchecked={row.get('vbl_unknown') if row.get('vbl_unknown') is not None else 'n/a'}"
    if row.get("steady_total") is not None and row.get("steady_phase_miss") is not None:
        text += (f" steady_phase_miss={row['steady_phase_miss']}/{row['steady_total']}"
                 f" ({percent('steady_phase_miss_pct')}) steady_miss={percent('steady_miss_pct')}")
    if row.get("counter_window_skew"):
        text += " counter_window_skew=" + ",".join(row["counter_window_skew"])
    return text


def format_compact(data: dict[str, Any], delta: dict[str, Any] | None = None) -> str:
    d = data["display_120hz"]
    c = data["color_panel"]
    g = data["gpu_sync"]
    p = data["power_cstate"]
    s = data["sched_io"]
    deep_pc = {True: "NONZERO", False: "0", None: "unknown"}[p["deep_pc_nonzero"]]
    lines = [
        f"120hz  : {_format_timing(d)} depth_mode={d['depth']} effective={d.get('effective_depth')} mark_p50/99={d['mark_p50_us']}/{d['mark_p99_us']}us late_prod={d['settled_after_deadline']}/{d['paired']}",
        f"color  : bpc={c['bpc']} dither={c['dither']} plane10={c['plane10']} bpc10={c['bpc10_active']}({c['bpc10_reason']}) unhandled={c['color_unhandled']} psr={c['psr_enabled']}(rdy={c['psr2_ready']}) fbc={c['fbc']} dmc={c['dmc_ver']}",
        f"gpu    : fallback={g['fallback_wakeups']} missed_irq={g['missed_irq']} tlb_rt={g['tlb_roundtrips']}({g['tlb_mean_us']}us) worker={g['worker_execs']} knobs=tlb:{g['tlb_inring']}/bind:{g['bind_async']}/irqw:{g['irq_wake']}/uf:{g['ufence_execs']}"
        + (f" wd_ban={g['watchdog_bans']}" if g.get("watchdog_bans") else ""),
        f"power  : e2_lim={p['e2_lim']} pc2={p['pc2']} pc3-10={deep_pc} cc6/7={p['cc6']}/{p['cc7']} pkg/ia/gt={p['p_pkg_mw']}/{p['p_ia_mw']}/{p['p_gt_mw']}mW {p['pkg_temp_c']}C fan={p['fan0_rpm']}/{p['fan1_rpm']} flmh={p['flmh_calls']}",
        f"sched  : hc_boost={s['hc_boost']} bg_E/P={s['bg_e']}/{s['bg_p']} fg_P/E={s['fg_p']}/{s['fg_e']} sleep_dis={s['sleep_disabled']} idle/display_min={s.get('idle_sleep_minutes')}/{s.get('display_sleep_minutes')} wifi={s['wifi_tx_mbps']}Mbps(NSS={s['wifi_nss']},MCS={s['wifi_mcs']},{s['wifi_channel']})",
    ]
    if g.get("dispatch_faults"):
        lines[2] += f" dispatch_faults={g['dispatch_faults']}"
    if delta is not None:
        dd, dc, dg, dp = delta["display_120hz"], delta["color_panel"], delta["gpu_sync"], delta["power_cstate"]
        lines.append(
            f"delta  : {_format_timing(dd)} color_unh={dc['color_unhandled']} "
            f"fallback={dg['fallback_wakeups']} missed_irq={dg['missed_irq']} flmh={dp['flmh_calls']} pc3={dp['pc3']} pc6={dp['pc6']}"
        )
        lines[-1] += f" elapsed={data.get('elapsed_ms')}ms"
    else:
        meta = f"meta   : elapsed={data.get('elapsed_ms')}ms"
        diag = data.get("diagnostics")
        if isinstance(diag, dict) and isinstance(diag.get("since_boot"), dict) and isinstance(diag.get("last_24h"), dict):
            sb, d24 = diag["since_boot"], diag["last_24h"]
            meta += (
                f" diag(boot/24h)=panic:{sb['panic']}/{d24['panic']}"
                f" stall:{sb['shutdown_stall']}/{d24['shutdown_stall']}"
                f" hang:{sb['hang_spin']}/{d24['hang_spin']}"
                f" wscpu:{sb['ws_cpu']}/{d24['ws_cpu']}"
            )
        lines.append(meta)
    return "\n".join(lines)


def cmd_counters(args: argparse.Namespace) -> int:
    cwd = Path.cwd()
    before = None
    if getattr(args, "diff", None):
        try:
            base_path = _resolve_caller_path(args.diff, cwd)
            before = json.loads(base_path.read_text(encoding="utf-8"))
            _validate_snapshot(before)
        except (OSError, ValueError, RuntimeError) as exc:
            print(f"counters --diff {args.diff}: {exc}", file=sys.stderr)
            return 2
    data = collect_counters()
    delta = diff_counters(before, data) if before is not None else None
    if getattr(args, "save", None):
        save_path = _guard_output_path(_resolve_caller_path(args.save, cwd), "--save")
        save_path.parent.mkdir(parents=True, exist_ok=True)
        save_path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if getattr(args, "json", False):
        payload = {"current": data, "delta": delta} if delta is not None else data
        print(json.dumps(payload, indent=2, ensure_ascii=False))
    else:
        print(format_compact(data, delta=delta))
    return 0
