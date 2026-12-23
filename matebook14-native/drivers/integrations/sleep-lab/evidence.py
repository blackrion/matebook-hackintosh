"""Check one normalized sleep interval. Never query or change the live machine."""

import argparse
import json
import sys
from pathlib import Path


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
        "automatic", "interval_valid", "interval", "soc_m", "ioe_p", "sn740", "residency_us",
        "last_lpm", "c_state_percent", "halt_c_state_percent", "halt_pc10_pct", "halt_pc2_pct",
        "pci_d_states", "blocker_report", "halt_blockers", "pipe_a_power", "backlight",
        "sleep_disabled", "root_domain"))
    if automatic:
        if record.get("interval_valid") is not True:
            issues.append("interval_valid")
        if "sleep_disabled" not in record:
            issues.append("sleep_disabled")
        for tile in ("soc_m", "ioe_p"):
            data = record.get(tile)
            if (not isinstance(data, dict) or data.get("valid") is not True
                    or type(data.get("generation")) is not int
                    or data["generation"] != record.get("cycle")):
                issues.append(tile)
    for key in ("pc10_pct", "slp_s0_pct", "soc_m_s0i2_1_pct", "ioe_p_s0i2_1_pct"):
        value = record.get(key)
        if type(value) not in (int, float) or not 0 < value <= 100:
            issues.append(key)
    if type(record.get("darkwakes")) is not int or record["darkwakes"] != 0:
        issues.append("darkwakes")
    cycle = record.get("cycle")
    expected = (f"#{cycle} D0 verified, CTL1/2 vs post-write: SleepAction same, "
                "WakeAction same, restore: D0 restored")
    if type(cycle) is not int or cycle < 1 or record.get("last_sleep") != expected:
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
