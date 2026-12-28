#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare two verify_six_pillars_live.py --json snapshots without probing the host."""
import argparse
import json
from pathlib import Path
import sys

PILLARS = ("display", "media", "cpu", "input", "io", "power")
COUNTERS = {"vbl_miss", "wd_ban", "unhandled", "input_frames_failed", "decode_fail_frames",
            "unknown_scans", "recoveries"}
RISING = {"pkg_temp_c", "battery_C", "fans_rpm", "failure", "acpi_error", "caffeinate",
          "SleepDisabled", "mach_absolute_time_regressions", "buffer_frames", "safety_frames",
          "latency_frames"}
FALLING = {"tx_mbps", "refresh_hz"}
TARGETS = dict(status="ok", smart_status="Verified", vectors="native_apple_stock", retired=True,
               scheduler="dualq", xcpm="1", step="streaming", i2c_last_result=0, bpc="10",
               psr2="1", fbc="1", bpc10_active="1", depth="CGSThirtyBitColor", pixels="2880 x 1920",
               controller=True, power=True, phy_mode=6, speed="16.0 GT/s", width="x4", offline_review="verified",
               XeVADriver_advertised=True, metal="spdisplays_metal3")


def fields(snapshot):
    def walk(path, value):
        if isinstance(value, dict):
            for key, child in value.items():
                yield from walk(path+"."+key, child)
        elif isinstance(value, list):
            for i, child in enumerate(value):
                yield from walk(f"{path}[{i}]", child)
        else:
            yield path, value

    result = {}
    for name in PILLARS:
        row = snapshot["pillars"][name]
        if row["status"] not in ("ok", "check") or not isinstance(row["observed"], dict) or not row["observed"]:
            raise ValueError("invalid pillar "+name)
        result[name+".status"] = row["status"]
        observed = dict(row["observed"])
        if "CoreAudio" in observed:
            observed.pop("CoreAudio_Hz", None)  # legacy projection duplicates sample_hz
        result.update(walk(name, observed))
    result.update(walk("errors", snapshot.get("errors", {})))
    return result


def classify(path, old, new, reboot):
    key = path.rsplit(".", 1)[-1].split("[")[0]
    if path.startswith("errors."):
        return "regression" if new else "recovered"
    if new is None or new == "":
        return "lost"
    if old is None or old == "":
        return "observed"
    if key in COUNTERS:
        if reboot or int(new) < int(old):
            return "reset"
        return "regression"
    if key in RISING | FALLING:
        worse = new > old if key in RISING else new < old
        return "regression" if worse else "improved"
    if key in TARGETS:
        return "recovered" if new == TARGETS[key] else "regression"
    if key in ("input_frames_sent", "keyboard_frames", "keyboard_backlight", "mode"):
        return "changed"
    return "drift"


def compare(before, after):
    a, b = fields(before), fields(after)
    reboot = before.get("boot") != after.get("boot")
    changes = []
    for path in sorted(a.keys() | b.keys()):
        old, new = a.get(path), b.get(path)
        if old == new:
            continue
        kind = classify(path, old, new, reboot)
        changes.append(dict(path=path, before=old, after=new, kind=kind))
    alerts = sum(c["kind"] in ("regression", "lost", "drift", "reset") for c in changes)
    return dict(boot_changed=reboot, alerts=alerts, changes=changes,
                pending=[k for k in PILLARS if b[k+".status"] == "check"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        result = compare(json.loads(args.before.read_text()), json.loads(args.after.read_text()))
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as exc:
        parser.error(str(exc))
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print(f"alerts={result['alerts']} boot_changed={result['boot_changed']} pending={result['pending']}")
        for c in result["changes"]:
            print("{kind:10} {path}  {before} -> {after}".format(**c))
    return int(bool(result["alerts"]))


if __name__ == "__main__":
    sys.exit(main())
