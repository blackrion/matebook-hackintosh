"""Read the latest current-boot sleep interval. Unknown measurements stay null."""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess

from evidence import (
    load_record,
    parse_ec_replay,
    parse_ish_status,
    parse_pme_status,
    parse_sata_devslp_exit,
    parse_sata_link_pm,
    parse_sn740,
    parse_tpm_crb,
)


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


def kext_version(bundle_id="com.labrouss.S0ixStandby"):
    for cmd in (("kextstat", "-b", bundle_id), ("kmutil", "showloaded", "--bundle-identifier", bundle_id)):
        text = read(*cmd).decode(errors="replace")
        match = re.search(rf"{re.escape(bundle_id)}\s+\(([^)]+)\)", text)
        if match:
            return match.group(1).strip()
    return None


def sleep_disabled(root, pm):
    values = [int(x) for x in re.findall(r"(?m)^\s*SleepDisabled\s+(-?\d+)\s*$", pm)]
    if root is not None:
        if type(root) not in (int, bool):
            return True
        values.append(root)
    return any(values) if values else None


def _parse_intervals(log, boot):
    if boot is None:
        return [], {}
    start = None
    events = set()
    latest = {}
    completed = []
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
                start, events, latest = (when, reason), set(), {}
            count += 1
        elif not start and kind in ("DarkWake", "Wake"):
            latest = {}
        elif start and kind == "DarkWake":
            if not reason:
                incomplete = True
            else:
                events.add((stamp, reason))
        elif start and kind == "Wake" and when > start[0]:
            transition = re.search(r"dark[ _-]*wake", reason, re.I)
            observed = None if incomplete or (transition and not events) else len(events)
            latest = dict(sleep_reason=start[1].strip(), sleep_epoch=start[0], wake_epoch=when,
                          seconds=when - start[0], sleep_count=count, darkwakes=observed,
                          clamshell_sleep="Clamshell Sleep" in start[1],
                          lid_open_wake=bool(re.search(r"lid[ ._-]*open", reason, re.I)),
                          rtc_wake=bool(re.search(r"\brtc\b", reason, re.I)),
                          wake_reason=reason.strip())
            completed.append(latest)
            start = None
            incomplete = False
    return completed, latest


def intervals(log, boot):
    """Return every completed current-boot Sleep -> Wake interval in order."""
    return _parse_intervals(log, boot)[0]


def interval(log, boot):
    """Only count timestamped transitions between sleep and a full wake."""
    return _parse_intervals(log, boot)[1]


def _sata_snapshot(driver):
    keys = (
        ("SATA link PM", "link_pm"),
        ("SATA Slumber", "slumber"),
        ("SATA D3", "d3"),
        ("SATA DevSleep exit", "devslp_exit"),
    )
    if not any(k in driver for k, _ in keys):
        return None
    sata = {field: driver.get(key) for key, field in keys}
    sata["parsed_link_pm"] = parse_sata_link_pm(sata["link_pm"])
    sata["parsed_devslp_exit"] = parse_sata_devslp_exit(sata["devslp_exit"])
    return sata


def normalize(driver, window, disabled, disk, *, version=None):
    seconds = window.get("seconds")
    cycle = driver.get("Sleep count")
    us = driver.get("Last residency us")
    hib = driver.get("Last cycle resumed from hibernation")
    # mach_absolute_time is rebased in Deep Idle. Use wall time, never action span.
    valid = (type(cycle) is int and cycle > 0 and type(seconds) in (int, float) and seconds > 0
             and cycle == window.get("sleep_count")
             and driver.get("Last DSM entry/exit") is True and disk is not None
             and hib is not True)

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
    pme_line = driver.get("PME status at wake")
    ec_replay_line = driver.get("EC replay result")
    tpm_line = driver.get("TPM CRB")
    ish_pm = driver.get("ISH PCI PM")
    ish_power = driver.get("ISH PCI power state")
    result = dict(
        automatic=True, interval_valid=valid, cycle=cycle,
        kext_version=version or driver.get("CFBundleVersion") or driver.get("S0ixStandby version"),
        last_sleep=driver.get("PCI-PM L1.2 last sleep"),
        c_state_percent=states, halt_c_state_percent=halt,
        pc10_pct=states.get("PC10"), halt_pc10_pct=halt.get("PC10"),
        halt_pc2_pct=halt.get("PC2"),
        slp_s0_pct=us / (seconds * 10000) if valid and type(us) is int else None,
        soc_m_s0i2_1_pct=soc_pct, ioe_p_s0i2_1_pct=ioe_pct,
        soc_m=soc, ioe_p=ioe, pci_d_states=driver.get("Last PCI D-states"),
        blocker_report=driver.get("SLP_S0 blocker report"),
        halt_blockers=driver.get("Last SLP_S0 blockers at halt"),
        sleep_disabled=disabled, sn740=disk, residency_us=us,
        total_residency_us=driver.get("Total residency us"),
        last_tsc_ticks=driver.get("Last TSC ticks"),
        hibernation_resume=hib,
        wake_source=driver.get("Last wake source"),
        pme_status_at_wake=pme_line,
        pme_wake_sources=parse_pme_status(pme_line),
        ec_replay_result=ec_replay_line,
        ec_replay=parse_ec_replay(ec_replay_line),
        ish_pci_pm=ish_pm,
        ish_power_state=ish_power,
        ish_status=parse_ish_status(ish_power or ish_pm),
        tpm_crb=tpm_line,
        tpm_status=parse_tpm_crb(tpm_line),
        sata=_sata_snapshot(driver),
        last_lpm=driver.get("Last LPM substates"), interval=window or None,
    )
    result["sn740_ctl"] = parse_sn740(result["last_sleep"])
    for key in ("darkwakes", "clamshell_sleep", "lid_open_wake", "rtc_wake"):
        result[key] = window.get(key)
    return json_ready(result)


def append_matrix(path, record, *, label="", wake_mode="clamshell", expected_cycles=None,
                  min_duration_seconds=60, boot_args=None, forbid_new_pme=False):
    """Append one normalized cycle record to an offline multi-round matrix file."""
    target = Path(path)
    if target.exists():
        matrix = load_record(target.read_text())
        if not isinstance(matrix, dict) or not isinstance(matrix.get("cycles"), list):
            raise ValueError("existing matrix file must be an object with a cycles list")
    else:
        matrix = dict(
            schema="flmh-s0ix-matrix-v1",
            label=label,
            kext_version=record.get("kext_version"),
            boot_args=boot_args or "",
            wake_mode=wake_mode,
            expected_cycles=expected_cycles,
            min_duration_seconds=min_duration_seconds,
            forbid_new_pme=forbid_new_pme,
            cycles=[],
        )
    if not matrix.get("kext_version") and record.get("kext_version"):
        matrix["kext_version"] = record["kext_version"]
    if boot_args and not matrix.get("boot_args"):
        matrix["boot_args"] = boot_args
    matrix["cycles"].append(json_ready(record))
    tmp = target.with_suffix(target.suffix + ".tmp")
    tmp.write_text(json.dumps(matrix, indent=2, allow_nan=False) + "\n")
    os.replace(tmp, target)
    return matrix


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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--append-matrix", type=Path,
                        help="append this read-only cycle snapshot to a matrix JSON file")
    parser.add_argument("--label", default="", help="label for a new matrix file")
    parser.add_argument("--wake-mode", choices=("clamshell", "rtc"), default="clamshell")
    parser.add_argument("--expected-cycles", type=int)
    parser.add_argument("--min-duration", type=int, default=60)
    parser.add_argument("--forbid-new-pme", action="store_true")
    args = parser.parse_args()

    root = single(registry("IOPMrootDomain"))
    pm = read("pmset", "-g").decode(errors="replace")
    state = sleep_disabled(root.get("SleepDisabled"), pm)
    boot = re.search(rb"sec = (\d+)", read("sysctl", "-n", "kern.boottime"))
    window = interval(read("pmset", "-g", "log").decode(errors="replace"),
                      int(boot[1]) if boot else None)
    fb = single([x for x in registry("IntelXeFramebuffer") if x.get("IntelXeFBPipe") == 0])
    stats = read("sysctl", "-n", "debug.intelxefb_backlight_stats").decode()
    disk = storage(registry("IOPCIDevice", 2), registry("IONVMeController"))
    result = normalize(single(registry("S0ixStandby")), window, state, disk,
                       version=kext_version())
    result.update(root_domain={key: root.get(key) for key in
                  ("AppleClamshellState", "AppleClamshellCausesSleep", "SleepDisabled")},
                  pipe_a_power=fb.get("IOPowerManagement", {}).get("CurrentPowerState"),
                  backlight={k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", stats)} or None)
    if args.append_matrix:
        boot_args = read("nvram", "boot-args").decode(errors="replace").strip()
        boot_args = boot_args.split("\t", 1)[1].strip() if "\t" in boot_args else ""
        matrix = append_matrix(
            args.append_matrix, result, label=args.label, wake_mode=args.wake_mode,
            expected_cycles=args.expected_cycles, min_duration_seconds=args.min_duration,
            boot_args=boot_args, forbid_new_pme=args.forbid_new_pme,
        )
        print(json.dumps(matrix, allow_nan=False))
        return
    print(json.dumps(result, allow_nan=False))


if __name__ == "__main__":
    main()
