"""Check one normalized sleep interval. Never query or change the live machine."""

import argparse
import json
import re
import sys
from pathlib import Path


def parse_sn740(line):
    if not isinstance(line, str):
        return None
    match = re.fullmatch(
        r"#(?P<cycle>[1-9][0-9]*) (?P<result>[^,]+), CTL1/2 vs post-write: "
        r"SleepAction (?P<sleep>[a-z_]+), WakeAction (?P<wake>[a-z_]+), "
        r"(?:preRestore (?P<pre_restore>[a-z_]+)"
        r"(?: EP (?P<ep_post>[0-9a-f]{8}/[0-9a-f]{8})->(?P<ep_pre>[0-9a-f]{8}/[0-9a-f]{8}))?, )?"
        r"restore: (?P<restore>.+)", line)
    return match.groupdict() if match else None


def sn740_verified(record, cycle):
    sample = parse_sn740(record.get("last_sleep"))
    if (not sample or record.get("sn740_ctl", sample) != sample
            or sample["cycle"] != str(cycle) or sample["result"] != "D0 verified"
            or sample["restore"] != "D0 restored"):
        return False
    if sample["pre_restore"] is None:
        return sample["sleep"] == sample["wake"] == "same"
    # A later D0 match cannot fill either missing Action sample.
    return (sample["sleep"] == sample["wake"] == sample["pre_restore"] == "unchanged"
            and sample["ep_post"] is not None and sample["ep_post"] == sample["ep_pre"]
            and "ffffffff" not in sample["ep_post"].split("/"))


def interval_matches(record):
    window = record.get("interval")
    disk = record.get("sn740")
    states = record.get("c_state_percent")
    if not all(isinstance(obj, dict) for obj in (window, disk, states)):
        return False
    start, end, seconds = (window.get(k) for k in ("sleep_epoch", "wake_epoch", "seconds"))
    us = record.get("residency_us")
    return (disk.get("pci") == "15b7:5017"
            and type(window.get("sleep_count")) is int and window["sleep_count"] == record.get("cycle")
            and type(window.get("darkwakes")) is int and window["darkwakes"] == record.get("darkwakes")
            and all(window.get(k) is record.get(k) for k in ("clamshell_sleep", "lid_open_wake"))
            and all(type(v) in (int, float) and 0 < v < 2**53 for v in (start, end, seconds))
            and end - start == seconds and type(us) is int and 0 < us <= seconds * 1000000
            and us / (seconds * 10000) == record.get("slp_s0_pct")
            and type(states.get("PC10")) in (int, float) and states["PC10"] == record.get("pc10_pct"))


def tile_matches(data, cycle, pct):
    if (not isinstance(data, dict) or data.get("valid") is not True
            or type(data.get("generation")) is not int or data["generation"] != cycle):
        return False
    ticks = []
    for phase in ("sleep", "wake"):
        side = data.get(phase)
        if not isinstance(side, dict):
            return False
        enable, value = side.get("enable"), side.get("s0i2_1_ticks")
        if (type(enable) is not int or not 0 <= enable < 0xffffffff or not enable & 2
                or type(value) is not int or not 0 <= value <= 0xffffffff):
            return False
        ticks.append(value)
    # Mirror publishTile's unsigned wrap, half-microsecond units and integer division.
    delta = (ticks[1] - ticks[0]) & 0xffffffff
    span = data.get("span_us")
    return (type(span) is int and 0 < span < (61 << 31) and delta * 61 <= span * 2
            and type(data.get("s0i2_1_delta")) is int and data["s0i2_1_delta"] == delta
            and type(data.get("s0i2_1_half_us")) is int and data["s0i2_1_half_us"] == delta * 61
            and pct == delta * 61 * 50 // span)


def check(record):
    if not isinstance(record, dict):
        raise ValueError("expected a single cycle object")
    issues = []
    root = record.get("root_domain", {})
    if not isinstance(root, dict):
        issues.append("root_domain")
        root = {}
    for obj, key in ((record, "sleep_disabled"), (root, "SleepDisabled")):
        if key in obj and (type(obj[key]) not in (bool, int) or obj[key] != 0):
            issues.append(key)
    # Legacy hand-written records have only the fields in example.json.
    automatic = any(key in record for key in (
        "automatic", "sn740_ctl", "interval_valid", "interval", "soc_m", "ioe_p", "sn740", "residency_us",
        "last_lpm", "c_state_percent", "halt_c_state_percent", "halt_pc10_pct", "halt_pc2_pct",
        "pci_d_states", "blocker_report", "halt_blockers", "pipe_a_power", "backlight",
        "sleep_disabled", "root_domain"))
    if automatic:
        if record.get("interval_valid") is not True or not interval_matches(record):
            issues.append("interval_valid")
        if "sleep_disabled" not in record:
            issues.append("sleep_disabled")
        for tile in ("soc_m", "ioe_p"):
            data = record.get(tile)
            if not tile_matches(data, record.get("cycle"), record.get(tile + "_s0i2_1_pct")):
                issues.append(tile)
    for key in ("pc10_pct", "slp_s0_pct", "soc_m_s0i2_1_pct", "ioe_p_s0i2_1_pct"):
        value = record.get(key)
        if type(value) not in (int, float) or not 0 < value <= 100:
            issues.append(key)
    if type(record.get("darkwakes")) is not int or record["darkwakes"] != 0:
        issues.append("darkwakes")
    cycle = record.get("cycle")
    if type(cycle) is not int or cycle < 1 or not sn740_verified(record, cycle):
        issues.append("SN740 D0 / cycle")
    for key in ("clamshell_sleep", "lid_open_wake"):
        if record.get(key) is not True:
            issues.append(key)
    return issues


def _no_duplicates(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate key: {key}")
        obj[key] = value
    return obj


def load_record(text):
    return json.loads(text, object_pairs_hook=_no_duplicates)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path, nargs="?", help="defaults to stdin")
    args = parser.parse_args()
    try:
        issues = check(load_record(args.record.read_text() if args.record else sys.stdin.read()))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps({"missing_or_failed": issues}))
    raise SystemExit(bool(issues))
