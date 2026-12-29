#!/usr/bin/env python3
"""Real-machine MacBook-parity field telemetry & soak probe (`./hacktion field`).

Measures only ground-truth hardware/OS signals on the live machine:
  1. DiagnosticReports triage (panics, shutdownStalls, hangs/spins, WindowServer cpu_resource)
  2. WindowServer real desktop presentation delta (vbl_miss, steady_miss, gpu fallback, flmh calls)
  3. powermetrics real package watts, PC2-PC10 residency, hardware IRQ storms & Idle Wake Ups
  4. Contamination detection (flags active IDE/agent/compiler noise instead of faking idle passes)
  5. Optional long-running soak loop (--soak-minutes) tracking thermal/memory/fault drift over time
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
import time
from typing import Any

TOOLS = Path(__file__).resolve().parents[1]
for p in (str(TOOLS), str(TOOLS / "perf-suite")):
    if p not in sys.path:
        sys.path.insert(0, p)

from hacktion_lib.counters import _format_timing, collect_counters, diff_counters
from hacktion_lib.paths import _guard_output_path, _resolve_caller_path
import idle_powermetrics as pm

DEV_NOISE_PREFIXES = (
    "T3 Code",
    "UURemote",
    "agy",
    "codex",
    "claude",
    "codebase-memory",
    "clang",
    "rustc",
    "ninja",
    "cargo",
    "swiftc",
    "xcodebuild",
)


def _run(cmd: list[str], timeout: float) -> tuple[int, str]:
    try:
        cp = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
        return cp.returncode, cp.stdout or ""
    except (OSError, subprocess.SubprocessError):
        return -1, ""


def _screen_locked() -> bool | None:
    rc, out = _run(["ioreg", "-n", "Root", "-d1", "-l"], timeout=4.0)
    if rc != 0:
        return None
    # LoginDone stays true on a locked console. Use the lock flag itself.
    m = re.search(r'"IOConsoleLocked"\s*=\s*(Yes|No)', out)
    if not m:
        m = re.search(r'"CGSSessionScreenIsLocked"\s*=\s*(Yes|No)', out)
    return m[1] == "Yes" if m else None


def _display_awake() -> bool | None:
    rc, out = _run(["ioreg", "-r", "-n", "IODisplayWrangler", "-d1", "-l"], timeout=4.0)
    current = re.search(r'"CurrentPowerState"\s*=\s*(\d+)', out)
    maximum = re.search(r'"MaxPowerState"\s*=\s*(\d+)', out)
    if rc or not current or not maximum or int(maximum[1]) == 0:
        return None
    return int(current[1]) == int(maximum[1])


def _windowserver_rss_mb() -> float | None:
    rc, out = _run(["ps", "-Aww", "-o", "rss=,comm="], timeout=4.0)
    if rc != 0:
        return None
    for line in out.splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) == 2 and Path(parts[1]).name == "WindowServer" and parts[0].isdigit():
            return round(int(parts[0]) / 1024.0, 1)
    return None


def parse_irq_vectors(text: str) -> dict[str, float]:
    """Sum per-vector interrupt rates across all CPUs from powermetrics text output."""
    totals: dict[str, float] = defaultdict(float)
    for m in re.finditer(r"Vector\s+0x[\da-f]+\s*\(([^)]+)\):\s*([\d.]+)\s+interrupts/sec", text, re.I):
        totals[m.group(1).strip()] += float(m.group(2))
    return {k: round(v, 2) for k, v in sorted(totals.items(), key=lambda kv: -kv[1])}


def parse_task_wakeups(text: str) -> list[dict[str, Any]]:
    """Extract all active task CPU & wakeup rows from powermetrics text output."""
    rows: list[dict[str, Any]] = []
    in_tasks = False
    for raw in text.splitlines():
        line = raw.strip()
        if line.startswith("***"):
            in_tasks = False
            continue
        if "Deadlines" in line and "Wakeups" in line and "CPU ms/s" in line:
            in_tasks = True
            continue
        if not in_tasks:
            continue
        clean = re.sub(r"\[\s*[\d.]+\s*\]", "", line)
        m = re.match(r"(.+?)\s+(-?\d+)\s+((?:\d+(?:\.\d+)?%?\s+){5,}\d+(?:\.\d+)?)(?:\s|$)", clean)
        if not m or m.group(1) in ("DEAD_TASKS", "ALL_TASKS"):
            continue
        pid = int(m.group(2))
        if pid < 0:
            continue
        vals = [float(v.rstrip("%")) for v in m.group(3).split()]
        if len(vals) < 6:
            continue
        rows.append({
            "name": m.group(1).strip(),
            "pid": pid,
            "cpu_ms_s": round(vals[0], 2),
            "short_2ms_s": round(vals[2], 2),
            "intr_wake_s": round(vals[4], 2),
            "pkg_idle_wake_s": round(vals[5], 2),
        })
    rows.sort(key=lambda r: (-r["intr_wake_s"], -r["cpu_ms_s"]))
    return rows


def _is_dev_noise(name: str) -> bool:
    return any(name.startswith(prefix) for prefix in DEV_NOISE_PREFIXES)


def collect_powermetrics(duration_s: float) -> dict[str, Any]:
    interval_ms = max(1000, int(round(duration_s * 1000)))
    rc, out = _run(
        ["sudo", "-n", "powermetrics", "-i", str(interval_ms), "-n", "1",
         "--samplers", "tasks,cpu_power,interrupts"],
        timeout=duration_s + 10.0,
    )
    if rc != 0 or not out.strip():
        return {"available": False, "error": "sudo powermetrics unavailable"}
    parsed = pm.parse_powermetrics(out)
    irqs = parse_irq_vectors(out)
    tasks = parse_task_wakeups(out)
    noise_tasks = [t for t in tasks if _is_dev_noise(t["name"])]
    # powermetrics reports total interrupt wakeups and the subset that woke
    # an idle package. Adding the columns counts those wakeups twice.
    noise_wake_s = round(sum(t["intr_wake_s"] for t in noise_tasks), 1)
    noise_cpu_ms_s = round(sum(t["cpu_ms_s"] for t in noise_tasks), 1)
    total_wake_s = round(sum(t["intr_wake_s"] for t in tasks), 1)
    hw_irqs = {k: v for k, v in irqs.items() if k.upper() not in ("TMR", "IPI")}
    return {
        "available": True,
        "task_count": len(tasks),
        "package_w": parsed.get("package_w"),
        "pc_pct": parsed.get("pc_pct", {}),
        "tmr_ipi_s": parsed.get("interrupts_s", {}),
        "top_hw_irqs_s": dict(list(hw_irqs.items())[:8]),
        "total_wake_s": total_wake_s,
        "package_idle_wake_s": round(sum(t["pkg_idle_wake_s"] for t in tasks), 1),
        "top_wake_tasks": tasks[:8],
        "dev_noise": {
            "contaminated": noise_wake_s > 100.0 or noise_cpu_ms_s > 150.0,
            "wake_s": noise_wake_s,
            "cpu_ms_s": noise_cpu_ms_s,
            "processes": [f"{t['name']}({t['intr_wake_s']:.0f}/s)" for t in noise_tasks[:5]],
        },
    }


_DEEP = ("pc3", "pc6", "pc7", "pc8", "pc9", "pc10")
_FAULTS = ("missed_irq", "watchdog_bans")
_DIAGS = ("panic", "hang_spin", "ws_cpu", "shutdown_stall", "ws_ips")


def _counter(value: Any) -> bool:
    return type(value) is int and value >= 0


def _deep_activity(sample: dict[str, Any]) -> bool | None:
    values = [sample["delta"]["power_cstate"].get(k) for k in _DEEP]
    if any(_counter(n) and n > 0 for n in values):
        return True
    return False if all(map(_counter, values)) else None


def _checked_deadlines(delta: dict[str, Any]) -> int | None:
    fields = ("vbl_due", "vbl_nophase", "vbl_unknown", "vbl_total", "vbl_miss")
    if not all(_counter(delta.get(key)) for key in fields):
        return None
    checked = delta["vbl_due"] + delta["vbl_nophase"]
    if (not delta["vbl_due"] or delta["vbl_total"] != checked + delta["vbl_unknown"]
            or delta["vbl_miss"] > checked):
        return None
    return checked


def _same_display(start, after):
    return (bool(start.get("boot_session_uuid"))
            and start["boot_session_uuid"] == after.get("boot_session_uuid")
            and all(_counter(start.get(k)) and start[k] == after["display_120hz"].get(k)
                    for k in ("pipe", "epoch")))


def evaluate_sample(sample: dict[str, Any]) -> dict[str, Any]:
    """Judge the observed window. A clean field window never signs off the machine."""
    blockers, gaps, warnings = [], [], []
    start = sample.get("start", {})
    after = sample["counters_after"]
    delta = sample["delta"]
    diag = after.get("diagnostics") or {}
    boot = diag.get("since_boot") or {}
    if (not diag.get("directories_scanned") or diag.get("scan_errors") != 0
            or not diag.get("boot_epoch") or not all(_counter(boot.get(k)) for k in _DIAGS)):
        gaps.append("incomplete DiagnosticReports coverage")
    for name in _DIAGS:
        if _counter(boot.get(name)) and boot[name]:
            blockers.append(f"{name} reports since boot ({boot[name]})")

    same_boot = bool(start.get("boot_session_uuid")) and start["boot_session_uuid"] == after.get("boot_session_uuid")
    dd = delta["display_120hz"]
    same_pipe = all(_counter(start.get(k)) and start[k] == after["display_120hz"].get(k)
                    for k in ("pipe", "epoch"))
    if not same_boot:
        gaps.append("boot session missing or changed")
    if not same_pipe:
        gaps.append("display pipe or epoch missing or changed")
    if not all(s.get("screen_locked") is False and s.get("display_awake") is True for s in (start, sample)):
        gaps.append("unlocked, powered desktop not confirmed at both endpoints")
    for k in ("scan_n", "flip_n"):
        if not _counter(dd.get(k)) or not dd[k]:
            gaps.append(f"missing/reset/empty {k}")
    if dd.get("counter_window_skew"):
        gaps.append("display counters span different windows")
    total, miss = _checked_deadlines(dd), dd.get("vbl_miss")
    if total is None:
        if "vbl_miss_pct" not in (dd.get("counter_window_skew") or ()):
            gaps.append("missing/reset/empty desktop deadline counters")
    elif same_boot and same_pipe:
        if miss * 100 >= total * 2:
            blockers.append(f"desktop vbl_miss {100 * miss / total:.2f}% ({miss}/{total})")
        if dd["vbl_unknown"]:
            gaps.append("unknown desktop deadlines")
    if same_boot and _counter(dd.get("reuse_timeouts")) and dd["reuse_timeouts"]:
        blockers.append(f"surface reuse timeouts +{dd['reuse_timeouts']}")
    for key in _FAULTS:
        n = delta["gpu_sync"].get(key)
        if not _counter(n):
            gaps.append(f"missing/reset gpu {key}")
        elif n:
            blockers.append(f"gpu {key} +{n}")
    fallback = delta["gpu_sync"].get("fallback_wakeups")
    if not _counter(fallback):
        gaps.append("missing/reset fallback_wakeups")
    elif fallback:
        warnings.append(f"gpu fallback_wakeups +{fallback}")
    bans = after["gpu_sync"].get("watchdog_bans")
    if _counter(bans) and bans:
        warnings.append(f"gpu watchdog_bans since boot={bans}")
        if after["gpu_sync"].get("last_ban"):
            warnings.append(after["gpu_sync"]["last_ban"])
    mask = after["gpu_sync"].get("dispatch_faults")
    if mask and int(mask, 16):
        warnings.append(f"GPU dispatch faults since boot={mask}")
    disabled = after["sched_io"].get("sleep_disabled")
    if disabled == 1:
        blockers.append("SleepDisabled=1 (system sleep disabled)")
    if disabled not in (0, 1) or start.get("sleep_disabled") != disabled:
        gaps.append("sleep policy missing or changed")
    if after["sched_io"].get("idle_sleep_minutes") == 0:
        warnings.append("idle sleep timer off (separate from SleepDisabled and temporary assertions)")

    power = sample["powermetrics"]
    noise = power.get("dev_noise") or {}
    watts = power.get("package_w")
    pc = power.get("pc_pct", {})
    if (not power.get("available") or type(watts) not in (int, float) or not math.isfinite(watts)
            or watts <= 0 or not power.get("task_count") or type(noise.get("contaminated")) is not bool
            or not all(k in pc for k in _DEEP)):
        gaps.append("incomplete powermetrics power, residency or task sample")
    deep = _deep_activity(sample)
    if deep is None:
        gaps.append("missing/reset package residency counters")
    elif not deep:
        # A busy desktop with no deep residency cannot establish an idle hardware fault.
        gaps.append("no PC3-PC10 progress in this window (idle not established)")
    for vec, rate in (power.get("top_hw_irqs_s") or {}).items():
        if rate >= 200.0:
            warnings.append(f"high IRQ rate {vec}={rate}/s")
    if noise.get("contaminated"):
        warnings.append(f"dev host noise active ({noise.get('wake_s')}/s wakeups)")
    status = ("FAIL" if blockers else "UNVERIFIED" if gaps else
              "CONTAMINATED" if noise.get("contaminated") else "PASS")
    return dict(status=status, blockers=blockers, gaps=gaps, warnings=warnings, signoff=False)


def sample_once(duration_s: float) -> dict[str, Any]:
    ts = datetime.now(timezone.utc).isoformat(timespec="seconds")
    start = dict(screen_locked=_screen_locked(), display_awake=_display_awake())
    before = collect_counters()
    start.update(boot_session_uuid=before["boot_session_uuid"],
                 gpu_sync={k: before["gpu_sync"].get(k) for k in _FAULTS},
                 sleep_disabled=before["sched_io"]["sleep_disabled"],
                 pipe=before["display_120hz"]["pipe"], epoch=before["display_120hz"]["epoch"])
    t0 = time.monotonic()
    pm_data = collect_powermetrics(duration_s)
    elapsed_s = round(time.monotonic() - t0, 2)
    if not pm_data.get("available") and elapsed_s < duration_s:
        time.sleep(max(0.0, duration_s - elapsed_s))
        elapsed_s = round(time.monotonic() - t0, 2)
    after = collect_counters()
    delta = diff_counters(before, after)
    sample = {
        "captured_utc": ts,
        "window_s": elapsed_s,
        "start": start,
        "screen_locked": _screen_locked(),
        "display_awake": _display_awake(),
        "windowserver_rss_mb": _windowserver_rss_mb(),
        "counters_after": after,
        "delta": delta,
        "powermetrics": pm_data,
    }
    sample["verdict"] = evaluate_sample(sample)
    return sample


def format_sample(sample: dict[str, Any]) -> str:
    after = sample["counters_after"]
    dd, dg, dp = sample["delta"]["display_120hz"], sample["delta"]["gpu_sync"], sample["delta"]["power_cstate"]
    p = after["power_cstate"]
    c = after["color_panel"]
    diag = after.get("diagnostics") or {}
    sb, d24, d7 = diag.get("since_boot") or {}, diag.get("last_24h") or {}, diag.get("last_7d") or {}
    pm_data = sample["powermetrics"]
    v = sample["verdict"]

    flmh_rate = round(dp["flmh_calls"] / sample["window_s"]) if isinstance(dp.get("flmh_calls"), int) and sample["window_s"] > 0 else None
    lines = [
        f"=== Field Reality Check [{v['status']}] ({sample['captured_utc']}, window={sample['window_s']}s, locked={sample['screen_locked']}) ===",
        f"  Diagnostics : boot(panic={sb.get('panic','?')} stall={sb.get('shutdown_stall','?')} hang={sb.get('hang_spin','?')} wscpu={sb.get('ws_cpu','?')} ws_ips={sb.get('ws_ips','?')})"
        f" | 24h(stall={d24.get('shutdown_stall',0)} hang={d24.get('hang_spin',0)} wscpu={d24.get('ws_cpu',0)})"
        f" | 7d(stall={d7.get('shutdown_stall',0)} hang={d7.get('hang_spin',0)} wscpu={d7.get('ws_cpu',0)})",
        f"  Desktop Δ   : {_format_timing(dd)}"
        f" depth_mode={after['display_120hz'].get('depth')} effective={after['display_120hz'].get('effective_depth')} gpu_fallback=+{dg.get('fallback_wakeups')} missed_irq=+{dg.get('missed_irq')} WS_RSS={sample['windowserver_rss_mb']}MB",
        f"  Power/Therm : pkg={p.get('p_pkg_mw')}mW temp={p.get('pkg_temp_c')}C fan={p.get('fan0_rpm')}/{p.get('fan1_rpm')}rpm"
        f" pc3-10_advanced={_deep_activity(sample)} psr={c.get('psr_enabled')}(rdy={c.get('psr2_ready')}) fbc={c.get('fbc')}"
        f" sleep_dis={after['sched_io'].get('sleep_disabled')} flmh_rate={flmh_rate}/s",
    ]
    if pm_data.get("available"):
        pc_str = " ".join(f"{k}:{val:.1f}%" for k, val in pm_data["pc_pct"].items()) or "unknown"
        hw_str = ", ".join(f"{k}={val}/s" for k, val in list(pm_data["top_hw_irqs_s"].items())[:5])
        wk_str = ", ".join(f"{t['name']}={t['intr_wake_s']:.0f}/s" for t in pm_data["top_wake_tasks"][:5])
        lines.append(f"  Powermetrics: pkg={pm_data['package_w']}W PC({pc_str}) TMR={pm_data['tmr_ipi_s'].get('tmr',0)}/s IPI={pm_data['tmr_ipi_s'].get('ipi',0)}/s")
        lines.append(f"  Top HW IRQs : {hw_str or 'none'}")
        lines.append(f"  Top Wakeups : total={pm_data['total_wake_s']}/s | {wk_str}")
        if pm_data["dev_noise"]["contaminated"]:
            lines.append(f"  Env Noise   : CONTAMINATED ({pm_data['dev_noise']['wake_s']}/s wakeups, {pm_data['dev_noise']['cpu_ms_s']}ms/s CPU: {', '.join(pm_data['dev_noise']['processes'])})")
    else:
        lines.append(f"  Powermetrics: unavailable ({pm_data.get('error')})")
    if diag.get("latest"):
        lines.append(f"  Latest Diag : {diag['latest'][0]['kind']} -> {diag['latest'][0]['name']}")
    if v["blockers"]:
        lines.append("  Blockers    : " + " ; ".join(v["blockers"]))
    if v["gaps"]:
        lines.append("  Unverified  : " + " / ".join(v["gaps"]))
    if v["warnings"]:
        lines.append("  Warnings    : " + " ; ".join(v["warnings"]))
    return "\n".join(lines)


def summarize_soak(samples: list[dict[str, Any]], *, interrupted=False) -> dict[str, Any]:
    if not samples:
        return dict(samples=0, final_status="UNVERIFIED", final_blockers=[],
                    gaps=["no completed windows"], interrupted=interrupted, signoff=False)
    states = Counter(s["verdict"]["status"] for s in samples)
    blockers = list(dict.fromkeys(b for s in samples for b in s["verdict"]["blockers"]))
    gaps = list(dict.fromkeys(g for s in samples for g in s["verdict"].get("gaps", [])))
    if interrupted:
        gaps.append("soak interrupted")
    # A new ban or missed interrupt can arrive during the gap between two samples.
    # Never attribute such an event to the next active desktop window.
    between = Counter()
    for prev, curr in zip(samples, samples[1:]):
        last = prev["counters_after"]
        start = curr.get("start", {})
        if not last.get("boot_session_uuid") or last.get("boot_session_uuid") != start.get("boot_session_uuid"):
            gaps.append("boot changed or missing between samples")
            continue
        if any(last["display_120hz"].get(k) != start.get(k) for k in ("pipe", "epoch")):
            gaps.append("display changed between samples")
        for k in _FAULTS:
            a, b = last["gpu_sync"].get(k), start.get("gpu_sync", {}).get(k)
            if not _counter(a) or not _counter(b) or b < a:
                gaps.append(f"missing/reset {k} between samples")
            elif b > a:
                between[k] += b - a
    blockers.extend(f"gpu {key} +{count} between samples" for key, count in between.items())
    status = ("FAIL" if blockers or states["FAIL"] else "UNVERIFIED" if gaps or states["UNVERIFIED"]
              else "CONTAMINATED" if states["CONTAMINATED"] else "PASS")
    measured = sum(s["window_s"] for s in samples)
    visible = [s["delta"]["display_120hz"] for s in samples
               if all(c.get("screen_locked") is False and c.get("display_awake") is True
                      for c in (s.get("start", {}), s))
               and _same_display(s["start"], s["counters_after"])
               and _checked_deadlines(s["delta"]["display_120hz"]) is not None]
    total = sum(_checked_deadlines(d) for d in visible)
    misses = sum(d["vbl_miss"] for d in visible)
    temps = [s["counters_after"]["power_cstate"]["pkg_temp_c"] for s in samples if s["counters_after"]["power_cstate"].get("pkg_temp_c") is not None]
    pkgs = [s["powermetrics"]["package_w"] for s in samples if s["powermetrics"].get("package_w") is not None]
    fans = [s["counters_after"]["power_cstate"][k] for s in samples for k in ("fan0_rpm", "fan1_rpm")
            if _counter(s["counters_after"]["power_cstate"].get(k))]
    rss = [s["windowserver_rss_mb"] for s in samples if s.get("windowserver_rss_mb") is not None]
    miss = [100 * d["vbl_miss"] / _checked_deadlines(d) for d in visible]
    deep = [_deep_activity(s) for s in samples]
    faults = {}
    for key in _FAULTS:
        increments = [s["delta"]["gpu_sync"].get(key) for s in samples]
        counts = [n for n in increments if _counter(n)]
        faults[key] = dict(measured_windows=len(counts), within=sum(counts) if counts else None,
                           between=between[key], affected_windows=sum(n > 0 for n in counts))
    return {
        "samples": len(samples),
        "first_utc": samples[0]["captured_utc"],
        "last_utc": samples[-1]["captured_utc"],
        "temp_c": {"min": min(temps), "median": round(median(temps), 1), "max": max(temps)} if temps else None,
        "package_w": {"min": min(pkgs), "median": round(median(pkgs), 2), "max": max(pkgs)} if pkgs else None,
        "fan_max_rpm": max(fans) if fans else None,
        "ws_rss_mb": {"start": rss[0], "end": rss[-1], "delta": round(rss[-1] - rss[0], 1)} if rss else None,
        "vbl_miss_pct": {"median": round(median(miss), 2), "max": max(miss)} if miss else None,
        "visible_deadlines": dict(windows=len(visible), total=total, misses=misses,
                                  unchecked=sum(d["vbl_unknown"] for d in visible),
                                  weighted_pct=round(100 * misses / total, 3) if total else None),
        "deep_pc_advanced": True if any(deep) else None if None in deep else False,
        "measured_s": round(measured, 2),
        "gpu_faults": faults,
        "status_counts": dict(states),
        "interrupted": interrupted,
        "last_status": samples[-1]["verdict"]["status"],
        "final_status": status,
        "final_blockers": blockers,
        "gaps": list(dict.fromkeys(gaps)),
        "signoff": False,
    }


def replay_soak(paths, interval, requested_s):
    """Recompute from durable samples after a collector exit, without probing this boot."""
    samples, starts, issues = [], [], []
    for path in paths:
        with path.open(encoding="utf-8") as source:
            for line_no, line in enumerate(source, 1):
                try:
                    row = json.loads(line)
                    stamp = datetime.fromisoformat(row["captured_utc"])
                    seconds = row["window_s"]
                    if (stamp.tzinfo is None or type(seconds) not in (int, float)
                            or not math.isfinite(seconds) or seconds <= 0):
                        raise ValueError("invalid window")
                    # A persisted verdict can come from an older evaluator.
                    row["verdict"] = evaluate_sample(row)
                except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
                    issues.append(f"{path.name} line {line_no}: incomplete or malformed window")
                    continue
                if starts and stamp <= starts[-1]:
                    issues.append(f"{path.name} line {line_no}: duplicate or out-of-order window")
                    continue
                starts.append(stamp)
                samples.append(row)
    report = summarize_soak(samples)
    if samples:
        gaps = [(b - a).total_seconds() - s["window_s"] for a, b, s in zip(starts, starts[1:], samples)]
        if any(g < -1 for g in gaps):
            issues.append("overlapping measurements")
        # Start stamps in legacy JSONL have one-second resolution.
        if any(g > interval+1 for g in gaps):
            issues.append("missing sampling interval")
        span = (starts[-1]-starts[0]).total_seconds() + samples[-1]["window_s"]
        report.update(first_utc=starts[0].astimezone(timezone.utc).isoformat(),
                      observed_span_s=round(span, 2), largest_unmeasured_gap_s=round(max([0, *gaps]), 2),
                      observed_boot_sessions=len({s.get("start", {}).get("boot_session_uuid") for s in samples
                                                  if s.get("start", {}).get("boot_session_uuid")}))
        if requested_s:
            report["requested_s"] = requested_s
            if span + max(0, interval - samples[-1]["window_s"]) + 1 < requested_s:
                issues.append("recording ended before the requested interval")
        else:
            issues.append("JSONL has no end marker or requested duration")
    if issues:
        report["gaps"].extend(issues)
        if report["final_status"] != "FAIL":
            report["final_status"] = "UNVERIFIED"
    report["signoff"] = False
    return report


def main() -> int:
    p = argparse.ArgumentParser(prog="hacktion field", description=__doc__)
    p.add_argument("--duration", type=float, default=5.0, help="Sampling window in seconds (default 5)")
    p.add_argument("--soak-minutes", type=float, default=0.0, help="Run continuous soak sampling for N minutes")
    p.add_argument("--interval", type=float, default=60.0, help="Seconds between soak samples (default 60)")
    p.add_argument("--out", help="Write JSON/JSONL output path (must be outside protected paths)")
    p.add_argument("--replay", nargs="+", type=Path,
                   help="Read existing JSONL windows in order. --soak-minutes sets the expected duration")
    p.add_argument("--json", action="store_true", help="Emit JSON output")
    p.add_argument("--strict", action="store_true", help="Require every window to pass (1 failure, 2 incomplete/noisy)")
    args = p.parse_args()
    if (not all(map(math.isfinite, (args.duration, args.soak_minutes, args.interval)))
            or args.duration <= 0 or args.interval <= 0 or args.soak_minutes < 0):
        p.error("duration and interval must be positive, soak minutes non-negative and all finite")

    def exit_code(status):
        return 0 if not args.strict or status == "PASS" else 1 if status == "FAIL" else 2

    if args.replay:
        if args.out:
            p.error("replay is read-only. Omit --out")
        try:
            summary = replay_soak([_resolve_caller_path(path, Path.cwd()) for path in args.replay],
                                  args.interval, args.soak_minutes * 60)
        except (OSError, UnicodeError, ValueError, KeyError, TypeError, AttributeError) as exc:
            p.error(str(exc))
        print(json.dumps({"summary": summary}, ensure_ascii=False, indent=2, allow_nan=False))
        return exit_code(summary["final_status"])

    out_path = _guard_output_path(_resolve_caller_path(args.out, Path.cwd()), "--out") if args.out else None
    if out_path:
        out_path.parent.mkdir(parents=True, exist_ok=True)

    if args.soak_minutes <= 0:
        sample = sample_once(args.duration)
        if out_path:
            out_path.write_text(json.dumps(sample, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(json.dumps(sample, indent=2, ensure_ascii=False) if args.json else format_sample(sample))
        return exit_code(sample["verdict"]["status"])

    started = time.monotonic()
    deadline = started + args.soak_minutes * 60.0
    interrupted = False
    samples: list[dict[str, Any]] = []
    try:
        while True:
            start = time.monotonic()
            remaining = deadline - start
            if samples and remaining < min(1.0, args.duration):
                break
            sample = sample_once(min(args.duration, max(0.001, remaining)))
            samples.append(sample)
            if out_path:
                with out_path.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps(sample, ensure_ascii=False) + "\n")
            if not args.json:
                print(format_sample(sample), flush=True)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            wait = min(start + args.interval, deadline) - time.monotonic()
            if wait > 0:
                time.sleep(wait)
    except KeyboardInterrupt:
        interrupted = True
    summary = summarize_soak(samples, interrupted=interrupted)
    summary["elapsed_s"] = round(time.monotonic() - started, 2)
    if args.json:
        print(json.dumps({"summary": summary, "samples": samples}, indent=2, ensure_ascii=False))
    else:
        print("\n=== Soak Summary ===")
        print(json.dumps(summary, indent=2, ensure_ascii=False))
    return 130 if interrupted else exit_code(summary["final_status"])


if __name__ == "__main__":
    raise SystemExit(main())
