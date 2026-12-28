#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only 25G342 power evidence. Missing telemetry stays unknown."""
import json
from pathlib import Path
import plistlib
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from power import blockers
from power.power_audit import devices, walk, delta, encode

WAKE = ("acpi-wake-gpe", "acpi-wake-s0-gpe", "acpi-wake-type", "_PRW", "_S0W", "IOPowerManagement")
S0IX = ("Sleep count", "Total residency us", "LPIT status", "Residency counter frequency",
        "PKG_CST_CONFIG_CONTROL", "C-state meter", "Lid device", "Power button device",
        "Power button", "EC filter", "EC GPE now", "EC wake", "LPSS PCI PM", "GPU",
        "Wi-Fi driver", "PCI-PM L1.2 (sleep)", "D3 unbound devices", "LTR ignore", "DSM enabled")
ROOT = ("IOSleepSupported", "SleepDisabled", "AppleClamshellState", "AppleClamshellCausesSleep")


def select(node, keys):
    return {key: node.get(key) for key in keys}


def inventory(services, acpi):
    pci, usb = devices(services)
    out = dict(pci=pci, usb=usb, wake={}, root={}, s0ix={}, nvme=[])
    for n, path in walk(acpi):
        if re.fullmatch(r"LID0?|PWRB|XHCI?|TXHC|RP\w+|I2C0|GPI0", n.get("IORegistryEntryName", "")):
            out["wake"]["/".join(path)] = select(n, WAKE)
    for n, _ in walk(services):
        cls = n.get("IOObjectClass")
        if cls == "IOPMrootDomain":
            out["root"] = select(n, ROOT)
        elif cls == "S0ixStandby":
            out["s0ix"] = select(n, S0IX)
        elif cls == "IONVMeController":
            out["nvme"].append(select(n, ("Model Number", "apst", "IOPowerManagement")))
    return out


def package(first, last):
    def counts(raw):
        return {k: int(v) for k, v in re.findall(r"\b(pc\d+)=(\d+)\b", raw)}
    ticks = delta(counts(first), counts(last))
    return dict(delta=ticks, deep=blockers.deep_progress(ticks))


def policy(context, assertions, log):
    flags = {k: int(v) for k, v in re.findall(
        r"(?m)^\s*(PreventUserIdleSystemSleep|PreventUserIdleDisplaySleep|PreventSystemSleep|ExternalMedia)\s+([01])$", assertions)}
    profile = context["profiles"].get(context["power"], {})
    events = re.findall(
        r"(?m)^(\d{4}-\d\d-\d\d [\d:]+ [+-]\d+)\s+(Sleep|Wake|DarkWake)\s+"
        r"(?=Entering Sleep|(?:Dark)?Wake from)", log)
    return dict(context=context, assertions=flags, recent_events=events[-10:],
                sleep_disabled=context["SleepDisabled"] == 1 if context["SleepDisabled"] is not None else None,
                idle_timer_off=profile["sleep"] == 0 if "sleep" in profile else None,
                usb_assertions=re.findall(r"=USB\b.*?owner=([^\n]+)", assertions))


def collect():
    def read(*args):
        return blockers.read(*args).decode(errors="replace")

    def plane(name):
        root = plistlib.loads(blockers.read("/usr/sbin/ioreg", "-alp", name))
        return root if isinstance(root, list) else [root]

    def counters():
        return read("/usr/sbin/sysctl", "-in", "debug.flmhpm.cstate_info")

    context = blockers.live()
    assertions = read("/usr/bin/pmset", "-g", "assertions")
    log = read("/usr/bin/pmset", "-g", "log")
    result = inventory(plane("IOService"), plane("IOACPIPlane"))
    result["policy"] = policy(context, assertions, log)
    loaded = read("/usr/bin/kmutil", "showloaded")
    result["drivers"] = sorted(name for name in re.findall(r"([\w.-]+\.[\w.-]+)\s+\(", loaded)
                               if re.search(r"Voodoo|FLMH|CPUFriend|HybridCores|S0ixStandby|NVMeFix|AirportItlwm|IntelXeFB", name, re.I))
    result["display"] = {}
    for key in ("psr_stats", "dmc_stats", "panel_snapshot"):
        raw = read("/usr/sbin/sysctl", "-in", "debug.intelxefb_" + key)
        result["display"][key] = dict(re.findall(r"(\w+)=(\S+)", raw))
    first = counters()
    if first.strip():
        time.sleep(2)
    result["package"] = package(first, counters())
    return result


if __name__ == "__main__":
    print(json.dumps(collect(), default=encode, indent=2))
