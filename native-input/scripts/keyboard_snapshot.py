#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the published HID elements and counters without opening the keyboard."""
import plistlib
import subprocess


def main():
    devices = plistlib.loads(subprocess.check_output(["ioreg", "-r", "-c", "FLMHKeyboard", "-a"]))
    if len(devices) != 1:
        raise SystemExit(f"Expected one FLMHKeyboard, found {len(devices)}")
    device = devices[0]
    elements = {(e["ReportID"], e["UsagePage"], e["Usage"])
                for group in device["Elements"] for e in group.get("Elements", [])
                if e.get("Type") == 2}
    consumer = (0x6F, 0x70, 0x79, 0x7A, 0xB5, 0xB6, 0xB7, 0xCD, 0xE2, 0xE9, 0xEA, 0x22A)
    expected = {(1, 7, u) for u in range(58, 70)} | {(2, 12, u) for u in consumer}
    if expected - elements:
        raise SystemExit(f"Missing HID elements (ID, page, usage): {sorted(expected - elements)}")
    print("HID elements present: F1-F12 and Consumer", *(f"{u:04X}" for u in consumer))
    total, *ring = device["FLMHUnknownScans"]
    print("Unknown scans:", total, *(f"{ring[i % len(ring)]:04X}"
                                    for i in range(max(0, total - len(ring)), total)))
    stats = device.get("FLMHKeyboardStats")
    if stats is None:
        print("FLMHKeyboardStats unavailable on this boot")
    else:
        print("Last E0: %04X" % stats.pop("last_e0"), stats)


if __name__ == "__main__":
    main()
