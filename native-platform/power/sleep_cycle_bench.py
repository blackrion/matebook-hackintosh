#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""只读采样。由机主在两次调用之间息屏或休眠。"""
import argparse
from datetime import datetime
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import time
from xml.parsers.expat import ExpatError

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import verify_tier1_live as base
from power import blockers, sleep_probe, tsc_probe


def last_cycle(log):
    sleep = cycle = None
    for line in log.splitlines():
        match = re.match(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d [+-]\d{4})\s+"
                         r"(Sleep|Wake)\s+(Entering Sleep state\b.*|Wake from\b.*)", line)
        if not match:
            continue
        stamp, kind, message = match.groups()
        ts = datetime.strptime(stamp, "%Y-%m-%d %H:%M:%S %z").timestamp()
        if kind == "Sleep":
            sleep = (ts, line.strip())
            cycle = None
        elif sleep and ts > sleep[0]:
            reason = re.search(r"due to (.+?)(?:\s+Using\b|$)", message.strip())
            cycle = dict(sleep_at=sleep[0], wake_at=ts, duration_seconds=int(ts-sleep[0]),
                         reason=reason[1] if reason else None, sleep=sleep[1], wake=line.strip())
            sleep = None
    return cycle


def display():
    raw = base.run("/usr/sbin/sysctl", "-n", "debug.intelxefb_panel_snapshot",
                   "debug.intelxefb_dmc_stats").decode()
    fields = dict(re.findall(r"\b(\w+)=(\S+)", raw))
    return dict(PSR2=int(fields["psr2"]), FBC=int(fields["fbc"]),
                DC5=dict(count=int(fields["dc5_count"]), allowed=int(fields["dc_allowed"]),
                         reason=fields["dc_reason"]))


def collect():
    start = time.time()
    boot = base.run("/usr/sbin/sysctl", "-n", "kern.bootsessionuuid").decode().strip()
    loaded = base.run("/usr/bin/kmutil", "showloaded").decode()
    if not re.search(r"\S+\.\w+\s+\(", loaded):
        raise ValueError("无法读取已加载驱动")
    clock = tsc_probe.sample()
    root = plistlib.loads(base.run("/usr/sbin/ioreg", "-alp", "IOService"))
    nodes = [p[-1] for p in base.walk(root)]

    standby = next((n for n in nodes if n.get("IOObjectClass") == "S0ixStandby"), {})
    s0ix = {"Sleep count": standby.get("Sleep count"), **sleep_probe.last_sleep(standby)}

    def owner(key):
        matches = [n for n in nodes if key in n]
        if len(matches) != 1:
            raise ValueError(f"{key} 服务数量异常 {len(matches)}")
        return matches[0]

    platform = owner("FLMHPlatformDiag")
    diag = platform["FLMHPlatformDiag"]
    touch = owner("FLMHDiag")["FLMHDiag"]
    stats = owner("FLMHStats")["FLMHStats"]
    keyboard = owner("FLMHKeyboardStats")["FLMHKeyboardStats"]
    gpu = base.gpu_sample()
    panel = display()
    cycle = last_cycle(base.run("/usr/bin/pmset", "-g", "log").decode(errors="replace"))
    raw = blockers.read("/usr/sbin/sysctl", "-in", "debug.flmhpm.cstate_info").decode()
    power = sleep_probe.power_snapshot(blockers.live(), panel, raw)
    return dict(s0ix=s0ix, power=power, mach_ticks=tsc_probe.absolute_clock()(), boot=boot,
                started=start, finished=time.time(), last_cycle=cycle,
                CpuTscSync=bool(re.search(r"\.CpuTscSync\s+\(", loaded)), tsc_monotonic=clock,
                platform=dict(wake_count=diag["wake_count"], pkg_temp_c=diag["pkg_temp_c"],
                              **{k: platform[k] for k in ("Fan0RPM", "Fan1RPM", "BatteryDeciKelvin",
                                                         "BacklightRestoreFailed", "HWPVerified")}),
                touchpad=dict(wake_count=stats.get("wake_count"), step=touch["step"], retries=touch["retries"],
                              input_frames_failed=stats["input_frames_failed"],
                              decode_fail_frames=stats["decode_fail_frames"]),
                keyboard=dict(led_syncs=keyboard.get("led_syncs"), wake_count=keyboard.get("wake_count"), recoveries=keyboard["recoveries"],
                              unknown_scans=keyboard["unknown_scans"]),
                gpu={k: gpu[k] for k in sorted(base.REQUIRED_COUNTERS)}, display=panel)


def compare(before, after):
    def delta(group, keys):
        result = {}
        for key in keys:
            a, b = before[group][key], after[group][key]
            if any(type(v) is not int or v < 0 for v in (a, b)):
                raise ValueError(f"无效读数 {group}.{key}")
            result[key] = b-a
        return result

    changes = dict(platform=delta("platform", ("wake_count", "pkg_temp_c", "Fan0RPM",
                                               "Fan1RPM", "BatteryDeciKelvin")),
                   touchpad=delta("touchpad", ("retries",)),
                   keyboard=delta("keyboard", ("recoveries", "unknown_scans")),
                   gpu=delta("gpu", sorted(base.REQUIRED_COUNTERS)))
    cycle = after["last_cycle"]
    observed = bool(cycle and before["finished"] < cycle["sleep_at"] < cycle["wake_at"] <= after["started"])
    checks = dict(same_boot=bool(before["boot"] and before["boot"] == after["boot"]),
                  gpu_faults=all(v == 0 for v in changes["gpu"].values()),
                  counters_intact=all(v >= 0 for group in ("touchpad", "keyboard")
                                      for v in changes[group].values()) and changes["platform"]["wake_count"] >= 0)
    for label, sample in (("before", before), ("after", after)):
        platform, touch = sample["platform"], sample["touchpad"]
        checks[label+"_platform"] = (platform["BacklightRestoreFailed"] is False
                                     and platform["HWPVerified"] is True)
        checks[label+"_touchpad"] = (touch["step"] == "streaming" and
                                    all(type(touch[k]) is int and touch[k] == 0
                                        for k in ("input_frames_failed", "decode_fail_frames")))
        checks[label+"_tsc_monotonic"] = (sample["CpuTscSync"] is False
                                         and tsc_probe.monotonic_passed(sample["tsc_monotonic"]))
    if "mach_ticks" in before or "mach_ticks" in after:
        x, y = before.get("mach_ticks"), after.get("mach_ticks")
        checks["clock_order"] = type(x) is int and type(y) is int and 0 <= x < y
    wake = {}
    for group in ("platform", "touchpad", "keyboard"):
        x, y = before[group].get("wake_count"), after[group].get("wake_count")
        available = x is not None and y is not None
        change = delta(group, ("wake_count",))["wake_count"] if available else None
        passed = change > 0 if available and observed and checks["same_boot"] else None
        wake[group] = dict(delta=change, passed=passed)
        if passed is not None:
            checks[group+"_woke"] = passed
    wake["backlight"] = dict(restored=after["platform"]["BacklightRestoreFailed"] is False
                             if observed and checks["same_boot"] else None)
    status = "FAIL"
    if all(checks.values()):
        if not observed:
            status = "no_system_sleep_observed"
        elif changes["platform"]["wake_count"] > 0:
            status = "PASS"
    return dict(status=status, system_sleep_observed=observed, checks=checks,
                delta=changes, wake=wake, power_diff=sleep_probe.power_diff(before, after),
                before=before, after=after)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--save", type=Path)
    mode.add_argument("--diff", type=Path)
    args = parser.parse_args()
    try:
        if args.save:
            snapshot = collect()
            args.save.write_text(json.dumps(snapshot, ensure_ascii=False, indent=2)+"\n")
            print(f"已保存 {args.save}，wake_count={snapshot['platform']['wake_count']}", file=sys.stderr)
            return 0
        before = json.loads(args.diff.read_text())
        result = compare(before, collect())
        cycle = result["after"]["last_cycle"]
        if result["system_sleep_observed"]:
            print(f"休眠 {cycle['duration_seconds']} 秒，唤醒原因 {cycle['reason']}", file=sys.stderr)
        else:
            print("no_system_sleep_observed，未验证系统睡醒", file=sys.stderr)
        print("Δ", result["delta"], "显示", result["after"]["display"],
              "醒后时钟倒退", result["after"]["tsc_monotonic"]["regressions"], file=sys.stderr)
        if result["status"] == "FAIL":
            print("检查失败", [k for k, ok in result["checks"].items() if not ok],
                  "请核对 wake_count 增量和采样证据", file=sys.stderr)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError,
            plistlib.InvalidFileException, ExpatError) as exc:
        result = dict(status="FAIL", error=str(exc))
        print(exc, file=sys.stderr)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    print(result["status"], file=sys.stderr)
    return {"PASS": 0, "FAIL": 1, "no_system_sleep_observed": 2}[result["status"]]


if __name__ == "__main__":
    sys.exit(main())
