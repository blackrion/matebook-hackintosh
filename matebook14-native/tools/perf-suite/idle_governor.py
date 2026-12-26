#!/usr/bin/env python3
"""Measure FLMH 125H package idle, physical P-core CC7 and wakeup pressure.

Read-only unless --clamp-bg or --restore is explicit. No elevation, daemon,
persistent power policy, or automatic selection of targets.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

from idle_policy import Darwin, Policy, wake_rates
from idle_powermetrics import STATES, parse_powermetrics
from smc_snapshot import smc_domains

# Measured logical topology of FLMH-XX-PCB, 125H with LP-E disabled.
P_CORES = ((0, 13), (9, 10), (11, 12), (14, 15))
E_CORES = range(1, 9)
PC = tuple("pc" + str(i) for i in STATES)
UINT64_MAX = 2**64 - 1
IDLE = "debug.flmhpm.idle_diag"
GPU = "debug.intelxe.idle_diag"
CST = "debug.flmhpm.cstate_info"
SMC = "debug.flmhpm.smc"
TSC = "machdep.tsc.frequency"
BOOT = "kern.bootsessionuuid"
NODES = (IDLE, CST, GPU, SMC, TSC, BOOT)


def read_nodes(names=NODES):
    # One sysctl invocation per endpoint. Partial output stays useful on
    # older kexts. Only these constant read selectors are ever accepted.
    if not set(names).issubset(NODES):
        raise ValueError("unknown telemetry selector")
    result = subprocess.run(["/usr/sbin/sysctl", *names], capture_output=True, timeout=5, text=True)
    text = result.stdout
    parts = re.split(r"(?m)^([\w.]+):[ \t]+", text)
    return {k: v.strip() for k, v in zip(parts[1::2], parts[2::2]) if k in names}


def integer(text):
    if not isinstance(text, str) or not re.fullmatch(r"(?:\d{1,20}|0[xX][\da-fA-F]{1,16})", text):
        return None
    n = int(text, 16 if text.lower().startswith("0x") else 10)
    return n if n < UINT64_MAX else None


def fields(line):
    result = {}
    for k, v in re.findall(r"\b(\w+)=([^\s(),]+)", line):
        result[k] = integer(v) if k not in result else None
    return result


def parse_flmh(text, cstates=""):
    # boot[n] contains its own pc2= and must never overwrite the live value.
    lines = (text or "").splitlines()
    head = fields(lines[0]) if lines else {}
    cst = fields(cstates)
    cores = {}
    for key, a, b, age in re.findall(r"\bc(\d+):(\d+)/(\d+)@(\d+)ms\b", text):
        cpu = int(key)
        if cpu in cores:
            cores[cpu] = None
        else:
            cores[cpu] = dict(cc6=integer(a), cc7=integer(b), age_ms=integer(age))
    return dict(uptime=head.get("uptime_ms"), epoch=head.get("epoch"), cores=cores,
                pkg={k: head.get(k, cst.get(k)) for k in PC}, c1d=cst.get("c1d"),
                limit=head.get("e2_lim", cst.get("lim")), hwp=head.get("hwp_on"))


def parse_gpu(text):
    raw = fields(text)
    live = raw.get("up") == 1 and raw.get("suspended") == 0
    counters = {}
    for key in ("rc6", "mc6"):
        value = raw.get(key + "_raw")
        valid = raw.get(key + "_valid") == 1 and value is not None and value < 0xffffffff
        counters[key] = value if live and valid else None
    return dict(counters=counters, forcewake={
        k: raw.get(k) if live else None for k in ("fw_gt", "fw_media", "fw_gtonly")
    })


def snapshot(raw):
    return dict(cpu=parse_flmh(raw.get(IDLE, ""), raw.get(CST, "")), gpu=parse_gpu(raw.get(GPU, "")),
                boot=raw.get(BOOT), tsc=integer(raw.get(TSC)), missing=[n for n in NODES if not raw.get(n)])


def percent(before, after, ticks, wrap=None):
    if before is None or after is None or not ticks or ticks <= 0:
        return None
    delta = after - before
    if wrap:
        if ticks >= wrap:
            return None
        delta %= wrap
    # Reject resets and implausible durations. Endpoint timestamps have
    # millisecond resolution, so tolerate a small sampling skew at full idle.
    if delta < 0 or delta > ticks * 1.01:
        return None
    return round(min(100.0, 100.0 * delta / ticks), 4)


def physical_sample(cpu, siblings, field):
    candidates = [cpu["cores"].get(i) for i in siblings]
    valid = [s for s in candidates if s and s[field] is not None
             and s["age_ms"] is not None and s["age_ms"] < 1000]
    if not valid or cpu["uptime"] is None:
        return None
    # SMT siblings share a physical residency counter. Use the newest
    # successful sample on that core, with its own timestamp at each end.
    s = min(valid, key=lambda v: v["age_ms"])
    if s["age_ms"] > cpu["uptime"]:
        return None
    return cpu["uptime"] - s["age_ms"], s[field]


def core_pct(a, b, siblings, key, tsc):
    x = physical_sample(a, siblings, key)
    y = physical_sample(b, siblings, key)
    if not x or not y or not tsc or y[0] - x[0] < 250:
        return None
    return percent(x[1], y[1], (y[0] - x[0]) * tsc / 1000)


def average(values):
    numbers = [v for v in values if v is not None]
    return round(sum(numbers) / len(numbers), 4) if numbers else None


def analyze(start, end, watts=(), wakeups=(), metrics=None):
    a, b = start["cpu"], end["cpu"]
    if not start["boot"] or start["boot"] != end["boot"] or a["epoch"] != b["epoch"]:
        raise ValueError("missing boot ID or crossed a boot/wake boundary")
    if b["epoch"] is not None and b["epoch"] % 2:
        raise ValueError("sampling while suspended")
    if a["uptime"] is None or b["uptime"] is None or b["uptime"] <= a["uptime"]:
        raise ValueError("missing FLMH uptime or invalid sample window")
    seconds = (b["uptime"] - a["uptime"]) / 1000
    tsc = end["tsc"] if start["tsc"] == end["tsc"] else None
    pc = {k: percent(a["pkg"][k], b["pkg"][k], seconds * tsc if tsc else None) for k in PC}
    cc7 = {f"{x}/{y}": core_pct(a, b, (x, y), "cc7", tsc) for x, y in P_CORES}
    cc6 = {str(x): core_pct(a, b, (x,), "cc6", tsc) for x in E_CORES}
    ga, gb = start["gpu"], end["gpu"]
    # MTL Render and Media residency counters have 1.28 us ticks.
    gpu = {k: percent(ga["counters"][k], gb["counters"][k], seconds * 1e9 / 1280, 1 << 32)
           for k in ("rc6", "mc6")}
    fw = [k for k in gb["forcewake"] if ga["forcewake"][k] or gb["forcewake"][k]]
    scarce = [k for k, v in cc7.items() if v is not None and v < 1]
    findings = []
    # A nonzero tick delta can still round to 0.0000%. Never report a
    # package stall from rounded percentages or incomplete counters.
    deep_flat = all(pc[k] is not None and a["pkg"][k] == b["pkg"][k] for k in PC[1:])
    if pc["pc2"] is not None and a["pkg"]["pc2"] == b["pkg"]["pc2"] and deep_flat:
        findings.append("package-stalled")
    elif pc["pc2"] is not None and deep_flat:
        findings.append("pc2-only")
    elif None in pc.values():
        findings.append("incomplete-package-counters")
    if scarce:
        findings.append("p-core-cc7-below-1pct")
        if b["c1d"] == 1:
            findings.append("c1-auto-demotion-enabled")
    if None in cc7.values():
        findings.append("missing-or-stale-p-core")
    if fw:
        findings.append("forcewake-observed")
    elif None in gpu.values() or any(v is None for g in (ga, gb) for v in g["forcewake"].values()):
        findings.append("incomplete-gt-telemetry")
    elif min(gpu.values()) >= 80:
        findings.append("gt-mostly-idle")
    else:
        findings.append("gt-activity-observed")
    if metrics:
        if metrics["short_timer_pids"]:
            findings.append("saved-sub-2ms-timers")
        if metrics["interrupts_s"]:
            findings.append("saved-timer-or-ipi-activity")
    if not watts:
        findings.append("no-fresh-package-power")
    return dict(seconds=seconds, epoch=b["epoch"], tsc_hz=tsc, pc_pct=pc,
                p_cc7_pct=cc7, e_cc6_pct=cc6, p_cc7_mean_pct=average(cc7.values()),
                starved_p_cores=scarce, c1d=b["c1d"], e2_limit=b["limit"], hwp_on=b["hwp"],
                gpu_pct=gpu, forcewake_seen=fw, package_w=average(watts), watt_samples=len(watts),
                wakeups=list(wakeups), saved_powermetrics=metrics, findings=findings,
                missing=sorted(set(start["missing"] + end["missing"])))


def sample_window(api, seconds, metrics=None, *, reader=read_nodes, clock=time.monotonic, wait=time.sleep):
    before = api.wakeups()
    first = reader()
    t0 = clock()
    deadline = t0 + seconds
    watts = []
    last_time = None
    # Do not average the same cached SMC reading repeatedly or mix A into B.
    while True:
        wait(min(1.0, max(0, deadline - clock())))
        final = clock() >= deadline
        current = reader() if final else reader((SMC,))
        p = smc_domains({"flmhpm.smc": current.get(SMC)})["p_pkg"]
        if p["status"] == "valid":
            sample_time = clock() - p["age_ms"] / 1000
            if sample_time >= t0 and (last_time is None or sample_time - last_time > 0.05):
                watts.append(p["value"] / 1000)
                last_time = sample_time
        if final:
            break
    after = api.wakeups()
    return analyze(snapshot(first), snapshot(current), watts, wake_rates(before, after, clock() - t0), metrics)


def compare(a, b):
    def diff(x, y):
        return None if x is None or y is None else round(y - x, 4)

    if a["epoch"] != b["epoch"] or a["tsc_hz"] != b["tsc_hz"]:
        raise ValueError("different power epochs or TSC frequencies")
    paired = {k: diff(v, b["p_cc7_pct"][k]) for k, v in a["p_cc7_pct"].items()}
    package = {k: diff(v, b["pc_pct"][k]) for k, v in a["pc_pct"].items()}
    power = diff(a["package_w"], b["package_w"])
    complete = None not in paired.values() and None not in package.values() and power is not None
    return dict(pc_pp=package, p_cc7_pp=paired, p_cc7_mean_pp=average(paired.values()),
                package_w=power, complete=complete)


def measure(api, seconds, settle, *, policy=None, allow=(), pids=(), sampler=sample_window, wait=time.sleep):
    a = sampler(api, seconds)
    clamped, restored = [], None
    if policy:
        clamped = policy.clamp(allow, pids)
    try:
        wait(settle)
        b = sampler(api, seconds)
        delta = compare(a, b)
        if policy:
            delta["policy_verified"] = policy.verified()
            delta["complete"] &= delta["policy_verified"]
    finally:
        if policy:
            restored = policy.restore()
    return dict(mode="clamped" if policy else "control", clamped=clamped, restore=restored,
                a=a, b=b, b_minus_a=delta)


def display(values, suffix):
    return " ".join(f"{key}={value}{suffix}" if value is not None else f"{key}=n/a"
                    for key, value in values.items())


def show_metrics(pm):
    print("已保存的 powermetrics 末次采样", display(pm["interrupts_s"], "/s"),
          display({"package": pm["package_w"]}, "W"))
    print("  ", display(pm["pc_pct"], "%"), "Core CC7", display(pm["cc7_pct"], "%"))
    print("  <2 ms 定时器与前台 QoS 均有活动的 PID", pm["foreground_timer_pids"])
    for task in pm["tasks"]:
        print("  ", task["name"], task["pid"],
              display({"<2ms": task["short_s"], "intr": task["intr_s"], "pkg": task["pkg_s"]}, "/s"))


def show_window(label, data):
    print(label, f'{data["seconds"]:.2f}s', display({"package": data["package_w"]}, "W"),
          f'采样数={data["watt_samples"]}')
    print("  ", display(data["pc_pct"], "%"))
    print("  P 核 CC7", display(data["p_cc7_pct"], "%"))
    print("  E 核 CC6", display(data["e_cc6_pct"], "%"))
    print("  GPU", display(data["gpu_pct"], "%"), "forcewake", data["forcewake_seen"])
    print("  观察结果", ", ".join(data["findings"]) or "未见明显异常")
    print("  同用户进程唤醒候选（与阻塞的因果关系待验证）")
    for task in data["wakeups"][:5]:
        print(f'    {task["pid"]} {task["name"]} intr={task["intr_s"]}/s pkg={task["pkg_s"]}/s')
    if data["saved_powermetrics"]:
        show_metrics(data["saved_powermetrics"])


def print_result(result):
    if "b_minus_a" in result:
        print("测量", result["mode"], "已降级 PID", result["clamped"], "恢复", result["restore"])
        show_window("A", result["a"])
        show_window("B", result["b"])
        delta = result["b_minus_a"]
        print("B − A", display(delta["pc_pp"], "pp"), display({"package": delta["package_w"]}, "W"))
        print("  P 核 CC7", display(delta["p_cc7_pp"], "pp"), "数据完整", delta["complete"])
    elif "p_cc7_pct" in result:
        show_window("FLMH", result)
    elif "interrupts_s" in result:
        show_metrics(result)
    else:
        print(json.dumps(result, ensure_ascii=False))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("report", "measure"), default="report", nargs="?",
                        help="measure uses two read-only windows unless --clamp-bg is present")
    parser.add_argument("--seconds", type=float, default=5, help="duration of each window (1..600 s)")
    parser.add_argument("--settle", type=float, default=2, help="pause before B (0..60 s)")
    parser.add_argument("--powermetrics", type=Path, help="saved text/plist, reported separately from live samples")
    parser.add_argument("--offline", action="store_true", help="only parse the saved powermetrics file")
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--clamp-bg", action="store_true",
                         help="apply taskpolicy -b to matching helpers, auto-restore after measure")
    actions.add_argument("--restore", action="store_true", help="remove only this user's recorded clamps")
    parser.add_argument("--allow", action="append", default=[], metavar="EXECUTABLE",
                        help="exact absolute path of a third-party helper, repeatable, no defaults")
    parser.add_argument("--pid", type=int, action="append", default=[], help="further restrict --allow")
    parser.add_argument("--state-dir", type=Path, default=Path.home() / ".local/state/flmh-idle")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    if not 1 <= args.seconds <= 600 or not 0 <= args.settle <= 60:
        parser.error("invalid duration or settling time")
    if (args.allow or args.pid) and not args.clamp_bg:
        parser.error("--allow and --pid need --clamp-bg")
    if args.clamp_bg and not args.allow:
        parser.error("--clamp-bg requires at least one --allow path")
    if args.mode == "measure" and (args.restore or args.powermetrics):
        parser.error("measure uses live counters, use report for --restore or saved powermetrics")
    if args.offline and not args.powermetrics:
        parser.error("--offline requires --powermetrics")
    if args.powermetrics and (args.clamp_bg or args.restore):
        parser.error("saved data cannot drive policy")
    try:
        pm = parse_powermetrics(args.powermetrics.read_bytes()) if args.powermetrics else None
        if args.offline:
            result = pm
        elif args.clamp_bg or args.restore:
            api = Darwin()
            boot = read_nodes((BOOT,)).get(BOOT)
            signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
            with Policy(api, args.state_dir, boot) as policy:
                if args.restore:
                    result = policy.restore()
                elif args.mode == "measure":
                    result = measure(api, args.seconds, args.settle, policy=policy, allow=args.allow, pids=args.pid)
                else:
                    result = dict(clamped=policy.clamp(args.allow, args.pid), state=str(policy.file))
        elif args.mode == "measure":
            result = measure(Darwin(), args.seconds, args.settle)
        else:
            result = sample_window(Darwin(), args.seconds, pm)
        if args.json:
            print(json.dumps(result, allow_nan=False, sort_keys=True))
        else:
            print_result(result)
        return int(args.mode == "measure" and not result["b_minus_a"]["complete"])
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError) as exc:
        print(f"idle_governor: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
