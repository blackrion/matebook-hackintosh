# SPDX-License-Identifier: MIT
"""Bounded package counter window. No policy writes or implicit privilege escalation."""
import argparse
import ctypes
from datetime import datetime
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from power.power_audit import devices, walk, delta, encode
from scripts.output import BASE, private, publish

ORDER = [
    "A · 先核对保活 PID 与到期时间，机主确认结束后复查断言和息屏。",
    "D · 核对 SleepDisabled、供电和 IA 功率，保持负载一致，记录静置窗口与息屏窗口。",
    "C · 安全弹出非启动外设后逐件断开，比较同一 location 的断言、IOPM 与 PC 增量。",
    "B · 原生显示接管签收后逐项复测 PSR2、DC5/6、FBC 活动及 120 Hz、色彩和恢复。",
    "D · 最后隔离 HWP 校正，保持 dualq 和拓扑不变，比较相同负载下的功率与延迟。"]


def read(tool, *args):
    return subprocess.check_output([tool, *args], env={"PATH": "/var/empty", "LC_ALL": "C"},
                                   timeout=30)


def fields(text, names):
    result = {}
    for name in names.split():
        m = re.search(r"\b"+name+r"=(\d+)(?:mW)?\b", text)
        result[name] = int(m[1]) if m else None
    return result


def assertions(text):
    return [dict(pid=int(pid), kind=kind) for pid, kind in re.findall(
        r"pid\s+(\d+)\(caffeinate\):[^\n]*?\s(Prevent\w+|UserIsActive)\b", text)]


def live():
    text, batt, custom = (read("/usr/bin/pmset", "-g", key).decode()
                          for key in ("assertions", "batt", "custom"))
    system = re.search(rb"(?m)^\s*SleepDisabled\s+(\d+)\s*$", read("/usr/bin/pmset", "-g"))
    profiles = {}
    current = None
    for line in custom.splitlines():
        if line.endswith(":"):
            current = profiles.setdefault(line.strip()[:-1], {})
        elif current is not None:
            pair = line.split()
            if len(pair) == 2 and pair[1].isdigit():
                current[pair[0]] = int(pair[1])
    source = re.search(r"'([^']+)'", batt)
    power = source[1] if source else None
    other = [dict(pid=int(pid), process=name, kind=kind)
             for pid, name, kind in re.findall(
                 r"pid\s+(\d+)\(([^)]+)\):[^\n]*?\s(\w+)\s+named:", text)
             if name != "caffeinate"]
    return dict(source="live pmset", policy_date=datetime.now().astimezone().isoformat(),
                caffeinate=assertions(text), other_processes=other, power=power,
                profiles=profiles, SleepDisabled=int(system[1]) if system else None)


def historical(folder):
    if not folder:
        return dict(source="unavailable", caffeinate=None, SleepDisabled=None, power=None)
    if not re.fullmatch(r"run\.[\w-]+", folder):
        raise ValueError("expected audit run name")
    root = private(BASE)/folder
    if root.is_symlink():
        raise ValueError("unsafe run")
    def load(name):
        path = root/(name+".json")
        if path.is_symlink():
            raise ValueError("unsafe snapshot")
        return json.loads(path.read_text())
    power, idle, window = map(load, ("power", "idle_delta", "idle_window"))
    env = window["environment"]
    if power["build"] != "25G342" or env["build"] != "25G342":
        raise ValueError("wrong snapshot build")
    m = re.search(r"\bSleepDisabled\s+(\d+)", "\n".join(power["policy"]))
    return dict(source="historical "+folder, policy_date=power["timestamp"], window_date=env["date"],
                caffeinate=assertions(idle["end"]["assertion_detail"]), power=env["power"],
                SleepDisabled=int(m[1]) if m else None)


def inventory(roots):
    pci, usb = devices(roots)
    for row in pci:
        for label, regex in (("ASPM", "aspm"), ("L1SS", r"l1[._ ]?(?:ss|su|1|2)")):
            row[label] = {k: v for k, v in row["exposed"].items() if re.search(regex, k, re.I)} or None
    owners = []
    for node, _ in walk(roots):
        for item in node.get("DriverPMAssertionsDetailed", []):
            m = re.fullmatch(r"com.apple.usb.externaldevice\.([0-9a-fA-F]{8})", item.get("Owner", ""))
            if m and item.get("Level", 0)>0:
                loc = m[1].lower()
                owners.append(dict(location=loc, id=item.get("ID"), level=item["Level"],
                                   matches=sum(u["location"] == loc for u in usb)))
    for u in usb:
        u["suspend_keys"] = sorted({k for part in [u]+u["interfaces"]
                                    for k in part["exposed"] if "suspend" in k.lower()})
    return dict(pci=pci, usb=usb, active_usb=owners,
                exposed={k: sum(r[k] is not None for r in pci) for k in ("ASPM","L1SS","pm")})


class UsageV0(ctypes.Structure):
    _fields_ = [("uuid", ctypes.c_ubyte * 16)] + [
        (key, ctypes.c_uint64) for key in
        "user system pkg_idle interrupt pageins wired resident footprint start exit".split()]


def process_wakeups():
    # Darwin SDK sys/resource.h rusage_info_v0, counters keyed by process lifetime.
    lib = ctypes.CDLL("/usr/lib/libproc.dylib")
    lib.proc_pid_rusage.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.POINTER(UsageV0)]
    rows = {}
    for pid in read("/bin/ps", "-axo", "pid=").split():
        usage = UsageV0()
        if lib.proc_pid_rusage(int(pid), 0, ctypes.byref(usage)) == 0:
            rows[int(pid), usage.start] = (usage.pkg_idle, usage.interrupt)
    return rows


def wake_rates(first, last, seconds):
    common = [k for k in first.keys() & last.keys()
              if all(a <= b for a, b in zip(first[k], last[k]))]
    result = dict(matched=len(common), start_readable=len(first), end_readable=len(last))
    for i, name in enumerate(("pkg_idle", "interrupt")):
        result[name+"_per_s"] = (round(sum(last[k][i]-first[k][i] for k in common)/seconds, 2)
                                 if common and seconds > 0 else None)
    return result


def deep_progress(ticks):
    deep = [ticks.get("pc"+str(n)) for n in (3, 6, 7, 8, 9, 10)]
    if any(value is not None and value > 0 for value in deep):
        return "observed"
    return "unknown" if None in deep else "no_progress"


def collect(context):
    errors = []
    def sysctl(key):
        try:
            return read("/usr/sbin/sysctl", "-n", key).decode().strip()
        except (subprocess.SubprocessError, OSError):
            errors.append(key)
            return ""
    def sample():
        raw = sysctl("debug.flmhpm.cstate_info")
        counts = {k: int(v) for k,v in re.findall(r"\b(pc\d+)=(\d+)", raw)}
        return dict(counts=counts, smc=sysctl("debug.flmhpm.smc"),
                    rescaled=fields("n="+sysctl("debug.flmhpm.rescaled"), "n")["n"])
    try:
        loaded = read("/usr/bin/kmutil", "showloaded").decode()
        names = re.findall(r"([\w.-]+\.[\w.-]+)\s+\(", loaded)
        drivers = sorted(n for n in names if re.search(
            r"voodoo|FLMH|X86PlatformPlugin|IntelHybridCores|CPUFriend|CpuTscSync", n, re.I)) if names else None
    except (OSError, subprocess.SubprocessError):
        drivers = None
    if drivers is None:
        errors.append("kmutil showloaded")
    roots = plistlib.loads(read("/usr/sbin/ioreg", "-alw0"))
    links = inventory(roots if isinstance(roots,list) else [roots])
    display = dict(psr=fields(sysctl("debug.intelxefb_psr_stats"),
                              "enabled requested psr2_ready psr2_active"),
                   dc=fields(sysctl("debug.intelxefb_dmc_stats"),
                             "dc_requested dc_allowed dc5_count dc6_count"),
                   panel=fields(sysctl("debug.intelxefb_panel_snapshot"), "fbc bpc"))
    def wakes():
        try:
            return process_wakeups()
        except (AttributeError, OSError, subprocess.SubprocessError):
            errors.append("proc_pid_rusage")
            return {}
    xcpm = {k: fields("n="+sysctl("machdep.xcpm."+k), "n")["n"]
            for k in ("mode", "pcps_mode", "vectors_loaded_count", "deep_idle_count",
                      "io_cst_control_enabled", "io_epp_boost_enabled", "epp_override")}
    start = time.monotonic()
    w0 = wakes()
    first = sample()
    time.sleep(5)
    last = sample()
    w1 = wakes()
    elapsed = time.monotonic()-start
    a, b = first["rescaled"], last["rescaled"]
    for point in (first, last):
        raw = point.pop("smc")
        point["mw"] = {k:v if k+"_state=valid" in raw else None
                       for k,v in fields(raw,"p_ia p_pkg p_gt").items()}
    context = context.copy()
    cpu = dict(loaded=drivers, xcpm=xcpm, process_wakeups=wake_rates(w0, w1, elapsed),
               scheduler=sysctl("kern.sched"), epp=sysctl("debug.flmhpm.epp"),
               epp_bat=sysctl("debug.flmhpm.epp_bat"), SleepDisabled=context.pop("SleepDisabled"),
               policy_source=context["source"] if "policy_date" in context else "unavailable", policy_date=context.get("policy_date"),
               rescaled_delta=b-a if None not in (a,b) and b>=a else None)
    ticks = delta(first["counts"], last["counts"])
    return dict(timestamp=datetime.now().astimezone().isoformat(), build=sysctl("kern.osversion"),
                seconds=elapsed, samples=[first,last], ticks=ticks, deep_progress=deep_progress(ticks),
                A=context, B=display, C=links, D=cpu, errors=errors, order=ORDER)


def render(r):
    def fmt(obj):
        return json.dumps(obj, default=encode, ensure_ascii=False)
    c = r["C"]
    lines = ["# PC3–PC10 分层观察", r["timestamp"]+" · "+r["build"],
             f'{r["seconds"]:.3f} s Δticks {fmt(r["ticks"])} · {r["deep_progress"]}',
             "普通负载窗口。唤醒率仅统计两端可读的同一进程，不是全机 IRQ 速率。null 表示缺失或计数回退。断言影响系统睡眠，不能单独证明包驻留因果。",
             "采集缺项 "+fmt(r["errors"]), "## A caffeinate、其他进程断言与供电策略", fmt(r["A"]),
             "## B 显示请求与活动", fmt(r["B"]), "## C PCIe 与 USB",
             f'{len(c["pci"])} PCI，属性暴露数 {fmt(c["exposed"])}。未暴露不代表关闭，IOPM 不等于链路驻留。',
             "|设备|ASPM|L1SS|IOPM 当前/最大|","|---|---|---|---|"]
    for p in c["pci"]:
        pm = p["pm"] or {}
        lines.append(f'|{p["path"].split("/")[-1]} {p["vid_did"]}|{fmt(p["ASPM"])}|{fmt(p["L1SS"])}|'
                     f'{pm.get("CurrentPowerState","?")}/{pm.get("MaxPowerState","?")}|')
    lines.extend(["", "活动 USB 驱动断言 "+fmt(c["active_usb"])])
    for u in c["usb"]:
        pm = u["pm"] or {}
        lines.append(f'- {u["location"]} {u["name"]} PM {pm.get("CurrentPowerState","?")}/'
                     f'{pm.get("MaxPowerState","?")} 挂起属性 {u["suspend_keys"]}，选择性挂起未验证')
    lines.extend(["## D CPU 与系统策略", fmt(r["D"]), "起止功率 mW "+fmt([s["mw"] for s in r["samples"]]),
                  "## 人工解阻验证顺序", *[f"{i}. {s}" for i,s in enumerate(r["order"],1)]])
    return "\n".join(lines)+"\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    option = parser.add_mutually_exclusive_group()
    option.add_argument("--history", help="prior run.NAME in private audit directory")
    option.add_argument("--live-assertions", action="store_true", help="read live pmset (default)")
    args = parser.parse_args()
    ctx = historical(args.history) if args.history else live()
    report = collect(ctx)
    publish(BASE/"PC_BLOCKERS.json", json.dumps(report, default=encode, indent=2, ensure_ascii=False)+"\n")
    publish(BASE/"PC_BLOCKERS.md", render(report))
