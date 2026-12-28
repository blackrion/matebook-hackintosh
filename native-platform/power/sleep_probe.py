#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only 25G342 power evidence. Missing telemetry stays unknown."""
import argparse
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


def last_sleep(node):
    def mapping(value):
        return value if isinstance(value, dict) else {}

    result = {}
    for key in ("Last C-state percent", "Last halt C-state percent"):
        result[key] = {k: v for k, v in mapping(node.get(key)).items()
                       if re.fullmatch(r"[PC]C\d+(?: \(boot core\))?", k)
                       and type(v) is int and 0 <= v <= 100} or "unknown"
    pci = mapping(node.get("Last PCI D-states"))
    states = {}
    incomplete = False
    for device, value in sorted(pci.items()):
        if device == "generation":
            continue
        match = re.fullmatch(r"([0-9a-fA-F]{4}) (D[0123](?:hot|cold)?) -> (D[0123](?:hot|cold)?)",
                             str(value))
        if not match:
            incomplete = True
            continue
        did, start, end = match.groups()
        states[device] = dict(device_id=did, before=start, after=end)
    result["Last PCI D-states"] = states or "unknown"
    result["pci_generation"] = pci.get("generation")
    blocked = [name for name, state in states.items() if state["before"] == state["after"] == "D0"]
    result["d0_blockers"] = blocked if blocked or (states and not incomplete) else "unknown"
    result["pci_complete"] = bool(states) and not incomplete
    diag = mapping(node.get("Last IOE-P diagnostics"))
    result["Last IOE-P diagnostics"] = {
        phase: mapping(diag.get(phase)).get("ungated", "unknown") for phase in ("sleep", "wake")}
    return result


def inventory(services, acpi):
    pci, usb = devices(services)
    out = dict(pci=pci, usb=usb, wake={}, root={}, s0ix=last_sleep({}), nvme=[])
    for n, path in walk(acpi):
        if re.fullmatch(r"LID0?|PWRB|XHCI?|TXHC|RP\w+|I2C0|GPI0", n.get("IORegistryEntryName", "")):
            out["wake"]["/".join(path)] = select(n, WAKE)
    for n, _ in walk(services):
        cls = n.get("IOObjectClass")
        if cls == "IOPMrootDomain":
            out["root"] = select(n, ROOT)
        elif cls == "S0ixStandby":
            out["s0ix"] = {**select(n, S0IX), **last_sleep(n)}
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


def power_snapshot(context, display, raw):
    return dict(SleepDisabled=context.get("SleepDisabled"), caffeinate=context.get("caffeinate"),
                PSR2=display.get("PSR2"), FBC=display.get("FBC"), DC5=display.get("DC5"),
                ticks={k: int(v) for k, v in re.findall(r"\b(pc\d+)=(\d+)\b", raw)})


def power_diff(before, after):
    # Sleep policy, panel features and package residency are separate evidence.
    a, b = before.get("power", {}), after.get("power", {})
    same_boot = bool(before.get("boot") and before["boot"] == after.get("boot"))
    ticks = delta(a.get("ticks", {}) if same_boot else {}, b.get("ticks", {}))
    result = dict(package=dict(delta=ticks, deep=blockers.deep_progress(ticks)))
    for key in ("SleepDisabled", "caffeinate", "PSR2", "FBC", "DC5"):
        old, new = a.get(key), b.get(key)
        result[key] = dict(before=old, after=new,
                           changed=old != new if old is not None and new is not None else None)
    # Only system/idle sleep assertions are policy blockers. Keep display-only
    # assertions in the raw evidence without attributing package residency.
    for label, snapshot in (("before", a), ("after", b)):
        assertions = snapshot.get("caffeinate")
        result["SleepDisabled"][label+"_blocked"] = (
            snapshot["SleepDisabled"] == 1 if snapshot.get("SleepDisabled") in (0, 1) else None)
        result["caffeinate"][label+"_blocked"] = (any(
            item["kind"] in ("PreventSystemSleep", "PreventUserIdleSystemSleep")
            for item in assertions) if assertions is not None else None)
    old, new = (p.get("DC5") or {} for p in (a, b))
    x, y = old.get("count"), new.get("count")
    result["DC5"]["delta"] = y-x if same_boot and type(x) is int and type(y) is int and 0 <= x <= y else None
    return result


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
    last = counters()
    result["package"] = package(first, last)
    result["boot"] = read("/usr/sbin/sysctl", "-n", "kern.bootsessionuuid").strip()
    panel, dmc = (result["display"][k] for k in ("panel_snapshot", "dmc_stats"))
    def number(fields, key):
        value = fields.get(key, "")
        return int(value) if value.isdecimal() else None
    status = dict(PSR2=number(panel, "psr2"), FBC=number(panel, "fbc"),
                  DC5=dict(count=number(dmc, "dc5_count"), allowed=number(dmc, "dc_allowed"),
                           reason=dmc.get("dc_reason")))
    result["power"] = power_snapshot(context, status, last)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--diff", type=Path, help="Compare with a saved sleep_probe JSON snapshot")
    args = parser.parse_args()
    result = collect()
    if args.diff:
        result["power_diff"] = power_diff(json.loads(args.diff.read_text()), result)
    print(json.dumps(result, default=encode, indent=2))
