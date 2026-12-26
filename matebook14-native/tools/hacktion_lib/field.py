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
from collections import defaultdict
from datetime import datetime, timezone
import json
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

from hacktion_lib.counters import collect_counters, diff_counters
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
    m = re.search(r'"CGSSessionScreenIsLocked"\s*=\s*(Yes|No)', out)
    if m:
        return m.group(1) == "Yes"
    if re.search(r'"kCGSessionLoginDoneKey"\s*=\s*Yes', out):
        return False
    return None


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
    rows.sort(key=lambda r: (-(r["intr_wake_s"] + r["pkg_idle_wake_s"]), -r["cpu_ms_s"]))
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
    noise_wake_s = round(sum(t["intr_wake_s"] + t["pkg_idle_wake_s"] for t in noise_tasks), 1)
    noise_cpu_ms_s = round(sum(t["cpu_ms_s"] for t in noise_tasks), 1)
    total_wake_s = round(sum(t["intr_wake_s"] + t["pkg_idle_wake_s"] for t in tasks), 1)
    hw_irqs = {k: v for k, v in irqs.items() if k.upper() not in ("TMR", "IPI")}
    return {
        "available": True,
        "package_w": parsed.get("package_w"),
        "pc_pct": parsed.get("pc_pct", {}),
        "tmr_ipi_s": parsed.get("interrupts_s", {}),
        "top_hw_irqs_s": dict(list(hw_irqs.items())[:8]),
        "total_wake_s": total_wake_s,
        "top_wake_tasks": tasks[:8],
        "dev_noise": {
            "contaminated": noise_wake_s > 100.0 or noise_cpu_ms_s > 150.0,
            "wake_s": noise_wake_s,
            "cpu_ms_s": noise_cpu_ms_s,
            "processes": [f"{t['name']}({t['intr_wake_s']:.0f}/s)" for t in noise_tasks[:5]],
        },
    }


def evaluate_sample(sample: dict[str, Any]) -> dict[str, Any]:
    """Evaluate hard MacBook-parity field blockers without synthetic composite scores."""
    blockers: list[str] = []
    warnings: list[str] = []
    after = sample["counters_after"]
    delta = sample["delta"]
    diag_boot = (after.get("diagnostics") or {}).get("since_boot") or {}
    if diag_boot.get("panic", 0) > 0:
        blockers.append(f"kernel panic since boot ({diag_boot['panic']})")
    if diag_boot.get("hang_spin", 0) > 0:
        blockers.append(f"hang/spin since boot ({diag_boot['hang_spin']})")
    if diag_boot.get("ws_cpu", 0) > 0:
        blockers.append(f"WindowServer cpu_resource since boot ({diag_boot['ws_cpu']})")
    if diag_boot.get("shutdown_stall", 0) > 0:
        blockers.append(f"shutdownStall since boot ({diag_boot['shutdown_stall']})")

    dd = delta["display_120hz"]
    if dd.get("vbl_total") and isinstance(dd.get("vbl_miss_pct"), (int, float)) and dd["vbl_miss_pct"] >= 2.0:
        blockers.append(f"desktop vbl_miss {dd['vbl_miss_pct']}% ({dd['vbl_miss']}/{dd['vbl_total']})")
    if delta["gpu_sync"].get("missed_irq", 0) and delta["gpu_sync"]["missed_irq"] > 0:
        blockers.append(f"gpu missed_irq +{delta['gpu_sync']['missed_irq']}")
    if after["gpu_sync"].get("watchdog_bans") and after["gpu_sync"]["watchdog_bans"] > 0:
        ban_info = after["gpu_sync"].get("last_ban") or ""
        warnings.append(f"gpu watchdog_bans={after['gpu_sync']['watchdog_bans']}" + (f" ({ban_info})" if ban_info else ""))

    pwr = after["power_cstate"]
    if pwr.get("deep_pc_nonzero") is False:
        blockers.append("package PC3-PC10 residency stuck at 0")
    if after["sched_io"].get("sleep_disabled") == 1:
        blockers.append("SleepDisabled=1 (system sleep disabled)")

    pm_data = sample["powermetrics"]
    if pm_data.get("available"):
        top_hw = pm_data.get("top_hw_irqs_s") or {}
        for vec, rate in top_hw.items():
            if rate >= 200.0:
                warnings.append(f"HW IRQ storm {vec}={rate}/s")
        if pm_data["dev_noise"]["contaminated"]:
            warnings.append(f"dev host noise active ({pm_data['dev_noise']['wake_s']}/s wakeups)")
    if sample.get("screen_locked") is True:
        warnings.append("screen locked (visible WindowServer presentation unverified)")

    status = "FAIL" if blockers else ("CONTAMINATED" if pm_data.get("dev_noise", {}).get("contaminated") else "PASS")
    return {"status": status, "blockers": blockers, "warnings": warnings}


def sample_once(duration_s: float) -> dict[str, Any]:
    ts = datetime.now(timezone.utc).isoformat(timespec="seconds")
    before = collect_counters()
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
        "screen_locked": _screen_locked(),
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
        f"  Diagnostics : boot(panic={sb.get('panic',0)} stall={sb.get('shutdown_stall',0)} hang={sb.get('hang_spin',0)} wscpu={sb.get('ws_cpu',0)})"
        f" | 24h(stall={d24.get('shutdown_stall',0)} hang={d24.get('hang_spin',0)} wscpu={d24.get('ws_cpu',0)})"
        f" | 7d(stall={d7.get('shutdown_stall',0)} hang={d7.get('hang_spin',0)} wscpu={d7.get('ws_cpu',0)})",
        f"  Desktop Δ   : vbl_miss={dd.get('vbl_miss')}/{dd.get('vbl_total')} ({dd.get('vbl_miss_pct')}%) steady_miss={dd.get('steady_miss_pct')}%"
        f" depth={after['display_120hz'].get('depth')} gpu_fallback=+{dg.get('fallback_wakeups')} missed_irq=+{dg.get('missed_irq')} WS_RSS={sample['windowserver_rss_mb']}MB",
        f"  Power/Therm : pkg={p.get('p_pkg_mw')}mW temp={p.get('pkg_temp_c')}C fan={p.get('fan0_rpm')}/{p.get('fan1_rpm')}rpm"
        f" pc3-10={'NONZERO' if p.get('deep_pc_nonzero') else '0'} psr={c.get('psr_enabled')}(rdy={c.get('psr2_ready')}) fbc={c.get('fbc')}"
        f" sleep_dis={after['sched_io'].get('sleep_disabled')} flmh_rate={flmh_rate}/s",
    ]
    if pm_data.get("available"):
        pc_str = " ".join(f"{k}:{val:.1f}%" for k, val in pm_data["pc_pct"].items()) or "all 0%"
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
    if v["warnings"]:
        lines.append("  Warnings    : " + " ; ".join(v["warnings"]))
    return "\n".join(lines)


def summarize_soak(samples: list[dict[str, Any]]) -> dict[str, Any]:
    temps = [s["counters_after"]["power_cstate"]["pkg_temp_c"] for s in samples if s["counters_after"]["power_cstate"].get("pkg_temp_c") is not None]
    pkgs = [s["powermetrics"]["package_w"] for s in samples if s["powermetrics"].get("package_w") is not None]
    fans = [max(s["counters_after"]["power_cstate"].get("fan0_rpm") or 0, s["counters_after"]["power_cstate"].get("fan1_rpm") or 0) for s in samples]
    rss = [s["windowserver_rss_mb"] for s in samples if s.get("windowserver_rss_mb") is not None]
    miss = [s["delta"]["display_120hz"]["vbl_miss_pct"] for s in samples if isinstance(s["delta"]["display_120hz"].get("vbl_miss_pct"), (int, float))]
    deep_any = any(s["counters_after"]["power_cstate"].get("deep_pc_nonzero") for s in samples)
    return {
        "samples": len(samples),
        "first_utc": samples[0]["captured_utc"],
        "last_utc": samples[-1]["captured_utc"],
        "temp_c": {"min": min(temps), "median": round(median(temps), 1), "max": max(temps)} if temps else None,
        "package_w": {"min": min(pkgs), "median": round(median(pkgs), 2), "max": max(pkgs)} if pkgs else None,
        "fan_max_rpm": max(fans) if fans else None,
        "ws_rss_mb": {"start": rss[0], "end": rss[-1], "delta": round(rss[-1] - rss[0], 1)} if rss else None,
        "vbl_miss_pct": {"median": round(median(miss), 2), "max": max(miss)} if miss else None,
        "deep_pc_ever_nonzero": deep_any,
        "final_status": samples[-1]["verdict"]["status"],
        "final_blockers": samples[-1]["verdict"]["blockers"],
    }


def main() -> int:
    p = argparse.ArgumentParser(prog="hacktion field", description=__doc__)
    p.add_argument("--duration", type=float, default=5.0, help="Sampling window in seconds (default 5)")
    p.add_argument("--soak-minutes", type=float, default=0.0, help="Run continuous soak sampling for N minutes")
    p.add_argument("--interval", type=float, default=60.0, help="Seconds between soak samples (default 60)")
    p.add_argument("--out", help="Write JSON/JSONL output path (must be outside protected paths)")
    p.add_argument("--json", action="store_true", help="Emit JSON output")
    p.add_argument("--strict", action="store_true", help="Return non-zero exit code if blockers exist")
    args = p.parse_args()

    out_path = _guard_output_path(_resolve_caller_path(args.out, Path.cwd()), "--out") if args.out else None
    if out_path:
        out_path.parent.mkdir(parents=True, exist_ok=True)

    if args.soak_minutes <= 0:
        sample = sample_once(args.duration)
        if out_path:
            out_path.write_text(json.dumps(sample, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(json.dumps(sample, indent=2, ensure_ascii=False) if args.json else format_sample(sample))
        return 1 if args.strict and sample["verdict"]["status"] == "FAIL" else 0

    deadline = time.monotonic() + args.soak_minutes * 60.0
    samples: list[dict[str, Any]] = []
    try:
        while True:
            sample = sample_once(args.duration)
            samples.append(sample)
            if out_path:
                with out_path.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps(sample, ensure_ascii=False) + "\n")
            if not args.json:
                print(format_sample(sample), flush=True)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            time.sleep(min(max(1.0, args.interval - args.duration), remaining))
    except KeyboardInterrupt:
        pass
    summary = summarize_soak(samples)
    if args.json:
        print(json.dumps({"summary": summary, "samples": samples}, indent=2, ensure_ascii=False))
    else:
        print("\n=== Soak Summary ===")
        print(json.dumps(summary, indent=2, ensure_ascii=False))
    return 1 if args.strict and summary["final_status"] == "FAIL" else 0


if __name__ == "__main__":
    raise SystemExit(main())
