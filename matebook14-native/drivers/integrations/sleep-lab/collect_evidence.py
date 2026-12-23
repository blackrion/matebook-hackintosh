"""Read the latest current-boot sleep interval. Unknown measurements stay null."""
from datetime import datetime
import json
import plistlib
import re
import subprocess

from evidence import parse_sn740


def read(*args):
    try:
        return subprocess.check_output(args, timeout=45, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError):
        return b""


def registry(cls, depth=1):
    raw = read("ioreg", "-a", "-r", "-c", cls, "-d", str(depth))
    return plistlib.loads(raw) if raw else []


def single(rows):
    return rows[0] if len(rows) == 1 else {}


def sleep_disabled(root, pm):
    values = [int(x) for x in re.findall(r"(?m)^\s*SleepDisabled\s+(-?\d+)\s*$", pm)]
    if root is not None:
        if type(root) not in (int, bool):
            return True
        values.append(root)
    return any(values) if values else None


def interval(log, boot):
    """Only count timestamped transitions between sleep and a full wake."""
    if boot is None:
        return {}
    start = None
    events = set()
    result = {}
    count = 0
    incomplete = False
    for line in log.splitlines():
        match = re.match(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d [+-]\d{4})\s+"
                         r"(Sleep|DarkWake|Wake)(?:[ \t]+(.*))?$", line)
        if not match:
            continue
        stamp, kind, reason = match.groups()
        reason = (reason or "").strip()
        # The event column can contain spaces ("Wake Requests"). Require
        # the transition verb even when a text export collapses all tabs.
        if kind == "Wake" and not re.match(
                r"(?:Wake from |DarkWake to FullWake\b|Wake due to )", reason):
            continue
        when = datetime.strptime(stamp, "%Y-%m-%d %H:%M:%S %z").timestamp()
        if when < boot:
            continue
        if kind == "Sleep" and reason.startswith("Entering Sleep"):
            # A dark wake can return to sleep before the user opens the lid.
            # Keep that entire sequence, never turn it into a zero-darkwake pass.
            if start and not events:
                incomplete = True
            if not start or not events:
                start, events, result = (when, reason), set(), {}
            count += 1
        elif not start and kind in ("DarkWake", "Wake"):
            result = {}
        elif start and kind == "DarkWake":
            if not reason:
                incomplete = True
            else:
                events.add((stamp, reason))
        elif start and kind == "Wake" and when > start[0]:
            transition = re.search(r"dark[ _-]*wake", reason, re.I)
            observed = None if incomplete or (transition and not events) else len(events)
            result = dict(sleep_reason=start[1].strip(), sleep_epoch=start[0], wake_epoch=when,
                          seconds=when - start[0], sleep_count=count, darkwakes=observed,
                          clamshell_sleep="Clamshell Sleep" in start[1],
                          lid_open_wake=bool(re.search(r"lid[ ._-]*open", reason, re.I)),
                          wake_reason=reason.strip())
            start = None
            incomplete = False
    return result


def normalize(driver, window, disabled, disk):
    seconds = window.get("seconds")
    cycle = driver.get("Sleep count")
    us = driver.get("Last residency us")
    # mach_absolute_time is rebased in Deep Idle. Use wall time, never action span.
    valid = (type(cycle) is int and cycle > 0 and type(seconds) in (int, float) and seconds > 0
             and cycle == window.get("sleep_count")
             and driver.get("Last DSM entry/exit") is True and disk is not None)
    def tile(name):
        key = f"Last {name} diagnostics"
        data = driver.get(key)
        pct = driver.get(f"Last {name} S0i2.1 percent")
        if (not isinstance(data, dict) or data.get("valid") is not True
                or type(data.get("generation")) is not int or data["generation"] != cycle):
            pct = None
        if isinstance(data, dict):
            data = dict(data)
            for phase in ("sleep", "wake"):
                side = data.get(phase)
                if isinstance(side, dict):
                    latch = side.get("latch_enable")
                    readable = type(latch) is int and 0 <= latch < 0xffffffff
                    # No latch writes. A readable value cannot date the latched bits.
                    data[phase] = dict(side, latch_enable_readable=readable,
                                       latch_freshness="unverified")
        return data, pct

    soc, soc_pct = tile("SOC-M")
    ioe, ioe_pct = tile("IOE-P")
    states = driver.get("Last C-state percent") or {}
    halt = driver.get("Last halt C-state percent") or {}
    result = dict(automatic=True, interval_valid=valid, cycle=cycle, last_sleep=driver.get("PCI-PM L1.2 last sleep"),
                  c_state_percent=states, halt_c_state_percent=halt,
                  pc10_pct=states.get("PC10"), halt_pc10_pct=halt.get("PC10"),
                  halt_pc2_pct=halt.get("PC2"),
                  slp_s0_pct=us / (seconds * 10000) if valid and type(us) is int else None,
                  soc_m_s0i2_1_pct=soc_pct, ioe_p_s0i2_1_pct=ioe_pct,
                  soc_m=soc, ioe_p=ioe, pci_d_states=driver.get("Last PCI D-states"),
                  blocker_report=driver.get("SLP_S0 blocker report"),
                  halt_blockers=driver.get("Last SLP_S0 blockers at halt"),
                  sleep_disabled=disabled, sn740=disk, residency_us=us,
                  last_lpm=driver.get("Last LPM substates"), interval=window or None)
    result["sn740_ctl"] = parse_sn740(result["last_sleep"])
    for key in ("darkwakes", "clamshell_sleep", "lid_open_wake"):
        result[key] = window.get(key)
    return json_ready(result)


def json_ready(value):
    if isinstance(value, bytes):
        return value.hex()
    if isinstance(value, dict):
        return {k: json_ready(v) for k, v in value.items()}
    if isinstance(value, list):
        return [json_ready(v) for v in value]
    return value


def storage(devices, controllers):
    by_id = {row["IORegistryEntryID"]: row for row in controllers if "IORegistryEntryID" in row}
    for pci in devices:
        if (pci.get("vendor-id"), pci.get("device-id")) != (bytes.fromhex("b7150000"),
                                                           bytes.fromhex("17500000")):
            continue
        for child in pci.get("IORegistryEntryChildren", []):
            child = by_id.get(child.get("IORegistryEntryID"), {})
            if ("NVMe" in child.get("IOObjectClass", "") and
                    "SN740" in child.get("Model Number", "")):
                return dict(pci="15b7:5017", address=pci.get("pcidebug"),
                            controller=child["IOObjectClass"], model=child["Model Number"],
                            power=child.get("IOPowerManagement", {}).get("CurrentPowerState"))


def main():
    root = single(registry("IOPMrootDomain"))
    pm = read("pmset", "-g").decode(errors="replace")
    state = sleep_disabled(root.get("SleepDisabled"), pm)
    boot = re.search(rb"sec = (\d+)", read("sysctl", "-n", "kern.boottime"))
    window = interval(read("pmset", "-g", "log").decode(errors="replace"),
                      int(boot[1]) if boot else None)
    fb = single([x for x in registry("IntelXeFramebuffer") if x.get("IntelXeFBPipe") == 0])
    stats = read("sysctl", "-n", "debug.intelxefb_backlight_stats").decode()
    disk = storage(registry("IOPCIDevice", 2), registry("IONVMeController"))
    result = normalize(single(registry("S0ixStandby")), window, state, disk)
    result.update(root_domain={key: root.get(key) for key in
                  ("AppleClamshellState", "AppleClamshellCausesSleep", "SleepDisabled")},
                  pipe_a_power=fb.get("IOPowerManagement", {}).get("CurrentPowerState"),
                  backlight={k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", stats)} or None)
    print(json.dumps(result, allow_nan=False))


if __name__ == "__main__":
    main()
