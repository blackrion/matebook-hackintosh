"""Decode Intel powermetrics text or NUL-separated plists without invoking it."""
from __future__ import annotations

import math
import plistlib
import re
from xml.parsers.expat import ExpatError

STATES = (2, 3, 6, 7, 8, 9, 10)


def number(value):
    return value if type(value) in (float, int) and 0 <= value < 1e15 and math.isfinite(value) else None


def rows(items):
    return [d for d in items if isinstance(d, dict)] if isinstance(items, list) else []


def empty():
    return dict(package_w=None, pc_pct={}, cc7_pct={}, interrupts_s={}, cpu_interrupts_s={}, tasks=[])


def interrupt(data, name, rate, cpu):
    matches = re.search(r"\b(TMR|TIMER|IPI)\b", name, re.I)
    if matches and number(rate) is not None:
        key = "ipi" if matches[1].lower() == "ipi" else "tmr"
        totals = data["interrupts_s"]
        totals[key] = round(totals.get(key, 0) + rate, 3)
        if type(cpu) is int and cpu >= 0:
            local = data["cpu_interrupts_s"].setdefault(str(cpu), {})
            local[key] = round(local.get(key, 0) + rate, 3)


def states(data, package, index, items):
    for name, percent in items:
        match = re.fullmatch(r"(?:P?C|CC)(10|[236789])", name.strip(), re.I)
        if not match or number(percent) is None or percent > 100:
            continue
        if package:
            data["pc_pct"]["pc" + match[1]] = round(percent, 4)
        elif match[1] == "7":
            data["cc7_pct"][str(index)] = round(percent, 4)


def plist_sample(doc):
    if not isinstance(doc, dict) or doc.get("invalid"):
        raise ValueError("invalid powermetrics sample")
    data = empty()
    cpu = doc.get("processor") or {}
    if not isinstance(cpu, dict):
        raise ValueError("invalid processor section")
    data["package_w"] = number(cpu.get("package_watts"))

    def read_states(node, package):
        items = [(s["name"], s["used_ratio"] * 100) for s in rows(node.get("c_states"))
                 if isinstance(s.get("name"), str) and number(s.get("used_ratio")) is not None]
        key = "package" if package else "core"
        if type(node.get(key)) is int:
            states(data, package, node[key], items)

    for package in rows(cpu.get("packages")):
        if data["package_w"] is None:
            data["package_w"] = number(package.get("package_watts"))
        read_states(package, True)
        for core in rows(package.get("cores")):
            read_states(core, False)
    for core in rows(cpu.get("cores")):
        read_states(core, False)
    for cpu_row in rows(doc.get("interrupts")):
        for v in rows(cpu_row.get("vectors")):
            interrupt(data, str(v.get("name", "")), v.get("events_per_s"), cpu_row.get("cpu"))
    for task in rows(doc.get("tasks")):
        if task.get("is_dead") or type(task.get("pid")) is not int or task["pid"] < 1:
            continue
        timers = {r.get("interval_ns"): number(r.get("wakeups_per_s"))
                  for r in rows(task.get("timer_wakeups")) if type(r.get("interval_ns")) is int}
        fg = [number(task.get(f"qos_user_{kind}_ms_per_s")) for kind in ("interactive", "initiated")]
        data["tasks"].append(dict(name=str(task.get("name", "?")), pid=task["pid"],
            short_s=timers.get(2000000), medium_s=timers.get(5000000),
            intr_s=number(task.get("intr_wakeups_per_s")), pkg_s=number(task.get("idle_wakeups_per_s")),
            foreground_ms_s=sum(fg) if None not in fg else None))
    return data


def text_sample(text):
    data = empty()
    task_rows = False
    sampled = False
    cpu = None
    qos_columns = False
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("***"):
            task_rows = False
            cpu = None
        if "Deadlines" in line and "Wakeups" in line and "CPU ms/s" in line:
            sampled = "samp ms/s" in line
            qos_columns = "U-Init" in line and "U-Intr" in line and not any(
                s in line for s in ("RPID", "SFI", "Bytes", "GPU ms/s", "QoS (L/T)"))
            task_rows = True
            continue
        if task_rows:
            # Both regular and --show-usage-summary rows. Discard the
            # bracketed totals before decoding the per-second fields.
            clean = re.sub(r"\[\s*[\d.]+\s*\]", "", line)
            match = re.match(r"(.+?)\s+(\d+)\s+((?:\d+(?:\.\d+)?%?\s+){5,}\d+(?:\.\d+)?)(?:\s|$)", clean)
            if match and match[1] not in ("DEAD_TASKS", "ALL_TASKS") and int(match[2]) > 0:
                fields = [float(v.rstrip("%")) for v in match[3].split()]
                i = 3 if sampled else 2
                if len(fields) >= i + 4:
                    short, medium, intr, pkg = fields[i:i + 4]
                    fg = sum(fields[i + 9:i + 11]) if qos_columns and len(fields) >= i + 11 else None
                    data["tasks"].append(dict(name=match[1], pid=int(match[2]), short_s=short,
                        medium_s=medium, intr_s=intr, pkg_s=pkg, foreground_ms_s=fg))
            continue
        cpu_match = re.fullmatch(r"CPU\s+(\d+):", line, re.I)
        if cpu_match:
            cpu = int(cpu_match[1])
        match = re.search(r"\bpackage power(?:\s*\([^)]*\))?\s*:\s*([\d.]+)\s*(m?W)\b", line, re.I)
        if match:
            data["package_w"] = number(float(match[1]) / (1000 if match[2].lower() == "mw" else 1))
        match = re.match(r"(Package|Core)\s+(\d+)\s+C-state residency:\s*(.*)", line, re.I)
        if match:
            items = re.findall(r"\b([PC]*C\d+):\s*(\d+(?:\.\d+)?)%", match[3], re.I)
            states(data, match[1].lower() == "package", match[2], [(k, float(v)) for k, v in items])
        match = re.match(r"Vector\s+0x[\da-f]+\s*\(([^)]+)\):\s*([\d.]+)\s+interrupts/sec", line, re.I)
        if match:
            interrupt(data, match[1], float(match[2]), cpu)
    return data


def parse_powermetrics(raw):
    """Report the latest complete sample, never sum rates across intervals."""
    if isinstance(raw, str):
        raw = raw.encode()
    if not raw.startswith(b"bplist"):
        raw = raw.strip(b"\0\r\n\t ")
    if raw.startswith((b"<?xml", b"<plist", b"bplist")):
        try:
            # Binary plists contain internal NULs. The CLI's multi-sample
            # stream uses XML plists separated by one NUL.
            blocks = [raw] if raw.startswith(b"bplist") else [b.strip() for b in raw.split(b"\0") if b.strip()]
            data = plist_sample(plistlib.loads(blocks[-1]))
        except (plistlib.InvalidFileException, ExpatError, IndexError, OverflowError) as exc:
            raise ValueError("invalid powermetrics plist") from exc
        count = len(blocks)
    else:
        blocks = re.split(r"(?im)^\s*\*+\s*Sampled system activity[^\n]*", raw.decode(errors="replace"))
        data = text_sample(blocks[-1])
        count = max(1, len(blocks) - 1)
    if data["package_w"] is None and not any(data[k] for k in ("pc_pct", "cc7_pct", "tasks", "interrupts_s")):
        raise ValueError("no recognized powermetrics counters in last sample")
    data["tasks"] = sorted(data["tasks"], key=lambda r: (
        -(r["short_s"] or 0), -(r["pkg_s"] or 0), -(r["intr_s"] or 0), r["pid"]))[:10]
    data["short_timer_pids"] = [t["pid"] for t in data["tasks"] if (t["short_s"] or 0) > 0]
    data["foreground_timer_pids"] = [t["pid"] for t in data["tasks"]
                                     if t["pid"] in data["short_timer_pids"] and (t["foreground_ms_s"] or 0) > 0]
    data["samples"] = count
    return data
