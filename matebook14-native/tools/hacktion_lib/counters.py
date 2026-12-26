"""Compact real-runtime kernel/hardware counter snapshot (`./hacktion counters`).

Aggregates the six high-signal runtime counter groups (120 Hz presentation,
Display 14 color/power, IntelXe sync/blocking, FLMH C-state/power, hybrid
scheduling & Wi-Fi/sleep) in a single <0.3s read-only pass, with optional
`--json`, `--save`, and `--diff` support for token-efficient verification.
"""
from __future__ import annotations

import argparse
import json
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
    "debug.nmxaccel_vbl_due",
    "debug.nmxaccel_vbl_miss",
    "debug.nmxaccel_depth",
    "debug.nmxaccel_present_window",
    "debug.nmxaccel_producer_summary",
    "debug.nmxaccel_color_unhandled",
    "debug.nmxaccel_color_stats",
    "debug.intelxefb_panel_snapshot",
    "debug.intelxefb_psr_stats",
    "debug.intelxe.stats",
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


def parse_counters(
    sysctls: dict[str, str],
    pmset_text: str = "",
    wdutil_text: str = "",
) -> dict[str, Any]:
    """Pure parser converting raw sysctl/pmset/wdutil text into compact counters."""
    vbl_due = _int_or_none(sysctls.get("debug.nmxaccel_vbl_due"))
    vbl_miss = _int_or_none(sysctls.get("debug.nmxaccel_vbl_miss"))
    vbl_miss_pct = (
        round((vbl_miss * 100.0) / vbl_due, 2)
        if vbl_due and vbl_due > 0 and vbl_miss is not None
        else None
    )
    pw = sysctls.get("debug.nmxaccel_present_window", "")
    ps = sysctls.get("debug.nmxaccel_producer_summary", "")
    cstats = sysctls.get("debug.nmxaccel_color_stats", "")
    panel = sysctls.get("debug.intelxefb_panel_snapshot", "")
    psr = sysctls.get("debug.intelxefb_psr_stats", "")
    xe = sysctls.get("debug.intelxe.stats", "")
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
            "vbl_due": vbl_due,
            "vbl_miss": vbl_miss,
            "vbl_miss_pct": vbl_miss_pct,
            "depth": _int_or_none(sysctls.get("debug.nmxaccel_depth")),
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
            "wifi_tx_mbps": wifi_tx,
            "wifi_nss": wifi_nss,
            "wifi_mcs": wifi_mcs,
            "wifi_channel": wifi_ch,
        },
    }


_COLOR_FIELDS = ("plane_gamma", "plane_gamma_id", "plane_gamma_ok", "degamma_ok", "plane_gamma_fail")
_CUMULATIVE_FIELDS: dict[str, tuple[str, ...]] = {
    "display_120hz": ("vbl_due", "vbl_miss"),
    "color_panel": ("color_unhandled", *_COLOR_FIELDS),
    "gpu_sync": ("fallback_wakeups", "missed_irq", "tlb_roundtrips", "worker_execs", "ufence_execs", "surface_fences_attached"),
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
            dd, dm = deltas.get("vbl_due"), deltas.get("vbl_miss")
            deltas["vbl_miss_pct"] = (round(dm * 100.0 / dd, 2)
                                      if type(dd) is int and dd > 0 and type(dm) is int else None)
        out[group] = deltas
    return out


def _run_quick(cmd: list[str], timeout: float = 2.0) -> str:
    try:
        cp = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
        return cp.stdout or ""
    except (OSError, subprocess.SubprocessError):
        return ""


def collect_counters() -> dict[str, Any]:
    t0 = time.monotonic()
    raw = _run_quick(["sysctl", "-i", *_COUNTER_SYSCTL_KEYS], timeout=4.0)
    sysctls = {k: "" for k in _COUNTER_SYSCTL_KEYS}
    sysctls.update(parse_sysctl_batch_output(raw, _COUNTER_SYSCTL_KEYS))
    pmset_text = _run_quick(["pmset", "-g"], timeout=2.0)
    # Non-interactive sudo -n wdutil info (~190ms) avoids 20s system_profiler stall; silently omitted if unavailable.
    wdutil_text = _run_quick(["sudo", "-n", "wdutil", "info"], timeout=2.0)
    data = parse_counters(sysctls, pmset_text=pmset_text, wdutil_text=wdutil_text)
    data["elapsed_ms"] = round((time.monotonic() - t0) * 1000.0, 1)
    return data


def format_compact(data: dict[str, Any], delta: dict[str, Any] | None = None) -> str:
    d = data["display_120hz"]
    c = data["color_panel"]
    g = data["gpu_sync"]
    p = data["power_cstate"]
    s = data["sched_io"]
    deep_pc = {True: "NONZERO", False: "0", None: "unknown"}[p["deep_pc_nonzero"]]
    lines = [
        f"120hz  : vbl_miss={d['vbl_miss']}/{d['vbl_due']} ({d['vbl_miss_pct']}%) depth={d['depth']} mark_p50/99={d['mark_p50_us']}/{d['mark_p99_us']}us late_prod={d['settled_after_deadline']}/{d['paired']}",
        f"color  : bpc={c['bpc']} dither={c['dither']} plane10={c['plane10']} bpc10={c['bpc10_active']}({c['bpc10_reason']}) unhandled={c['color_unhandled']} psr={c['psr_enabled']}(rdy={c['psr2_ready']}) fbc={c['fbc']} dmc={c['dmc_ver']}",
        f"gpu    : fallback={g['fallback_wakeups']} missed_irq={g['missed_irq']} tlb_rt={g['tlb_roundtrips']}({g['tlb_mean_us']}us) worker={g['worker_execs']} knobs=tlb:{g['tlb_inring']}/bind:{g['bind_async']}/irqw:{g['irq_wake']}/uf:{g['ufence_execs']}",
        f"power  : e2_lim={p['e2_lim']} pc2={p['pc2']} pc3-10={deep_pc} cc6/7={p['cc6']}/{p['cc7']} pkg/ia/gt={p['p_pkg_mw']}/{p['p_ia_mw']}/{p['p_gt_mw']}mW {p['pkg_temp_c']}C fan={p['fan0_rpm']}/{p['fan1_rpm']} flmh={p['flmh_calls']}",
        f"sched  : hc_boost={s['hc_boost']} bg_E/P={s['bg_e']}/{s['bg_p']} fg_P/E={s['fg_p']}/{s['fg_e']} sleep_dis={s['sleep_disabled']} wifi={s['wifi_tx_mbps']}Mbps(NSS={s['wifi_nss']},MCS={s['wifi_mcs']},{s['wifi_channel']})",
    ]
    if delta is not None:
        dd, dc, dg, dp = delta["display_120hz"], delta["color_panel"], delta["gpu_sync"], delta["power_cstate"]
        lines.append(
            f"delta  : vbl_miss={dd['vbl_miss']}/{dd['vbl_due']} ({dd['vbl_miss_pct']}%) color_unh={dc['color_unhandled']} "
            f"fallback={dg['fallback_wakeups']} missed_irq={dg['missed_irq']} flmh={dp['flmh_calls']} pc3={dp['pc3']} pc6={dp['pc6']}"
        )
    lines.append(f"meta   : elapsed={data.get('elapsed_ms')}ms")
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
