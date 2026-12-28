#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only Tier 1 snapshot. JSON on stdout, human diagnostics on stderr."""
import json
import plistlib
import re
import subprocess
import sys
import time
from xml.parsers.expat import ExpatError

EXIT = {"PASS": 0, "FAIL": 1, "LEGACY_BOOT_DETECTED": 2}
CORE = {"AppleSmartBattery", "AppleUSBXHCIPCI", "AppleBacklightDisplay",
        "AppleHDAController", "AppleHDAEngineOutput"}
LEGACY = re.compile(r"(?:^|\.)(?:VoodooI2C\w*|VoodooInput|VoodooPS2\w*|voodoo\.driver\.PS2\w*)(?:\.|$)", re.I)
COUNTERS = {"page_faults": r"page faults (\d+)", "gt_resets": r"GT resets (\d+)",
            "context_resets": r"GuC context resets (\d+)", "watchdog": r"watchdog (\d+)",
            "cat_errors": r"CAT errors (\d+)", "dispatch_mask": r"mtl_dispatch 1 faults (0x[\da-fA-F]+)\b"}
REQUIRED_COUNTERS = COUNTERS.keys() - {"dispatch_mask"}


# Published MT2 Feature responses on 25G342 (D3, D0, A1, D9, 7F).
FEATURES = {"Sensor Rows": 22, "Sensor Columns": 30, "Max Packet Size": 1378,
            "Sensor Region Descriptor": bytes.fromhex("0201001401001e00021402010e0200"),
            "Sensor Region Param": bytes.fromhex("00000500fc01"),
            "Sensor Surface Descriptor": bytes.fromhex("f02d00002f1b000044e352ffbd1ee426"),
            "Critical Errors": 0, "Critical Errors Accumulator": 0}


def run(*args):
    return subprocess.check_output(args, timeout=15, stderr=subprocess.PIPE)


def gpu_sample():
    try:
        raw = run("/usr/sbin/sysctl", "-i", "-n", "debug.intelxe.stats", "debug.intelxe.waitlat_stats").decode()
    except (OSError, subprocess.SubprocessError):
        return {}
    if "mtl_dispatch 1 faults" in raw and not re.search(COUNTERS["dispatch_mask"], raw):
        return {}
    return {name: int(match[1], 0) for name, pattern in COUNTERS.items()
            if (match := re.search(pattern, raw))}


def scans(ring):
    if not isinstance(ring, list) or len(ring) != 33 or any(
            type(n) is not int or n < 0 or n >= 1 << (32 if i else 64) for i, n in enumerate(ring)):
        return None
    total = ring[0]
    events = []
    for i in range(max(0, total-32), total):
        raw = ring[1+i % 32]
        prefix = {1: "EC", 2: "EC"}.get(raw >> 16, "E0" if raw >> 8 == 0xe0 else "Set1")
        up = raw >> 16 == 2 if prefix == "EC" else bool(raw & 0x80)
        events.append(dict(index=i+1, raw=f"0x{raw:04X}", source=prefix, action="松开" if up else "按下"))
    return dict(total=total, overwritten=max(0, total-32), events=events)


def walk(node, parents=()):
    path = parents + (node,)
    yield path
    for child in node.get("IORegistryEntryChildren", []):
        yield from walk(child, path)


def evaluate(loaded, root, before, after):
    bundles = set(re.findall(r"([\w.-]+\.[\w.-]+)\s+\(", loaded))
    legacy = sorted(b for b in bundles if LEGACY.search(b))
    classes = set()
    surfaces = []
    inputs = []
    keyboards = []
    for path in walk(root):
        names = tuple(n.get("IOObjectClass") for n in path)
        classes.add(names[-1])
        if names[-5:] == ("FLMHLpss", "FLMHTouchpad", "IOHIDInterface",
                          "AppleMultitouchTrackpadHIDEventDriver", "AppleMultitouchDevice"):
            inputs.append((path[-5].get("FLMHDiag"), path[-4].get("FLMHStats")))
            interface, _, device = path[-3:]
            surfaces.append(dict(vendor=interface.get("VendorID"), product=interface.get("ProductID"),
                                 width=device.get("Sensor Surface Width"), height=device.get("Sensor Surface Height"),
                                 multitouch_id=device.get("Multitouch ID"),
                                 feature_mismatch=[k for k, v in FEATURES.items() if device.get(k) != v]))
        if names[-3:] == ("IOACPIPlatformDevice", "FLMHSet1Provider", "FLMHKeyboard"):
            acpi = path[-3]
            if acpi.get("IORegistryEntryName") == "PS2K" and b"PNP0303" in acpi.get("compatible", b"").split(b"\0"):
                keyboards.append(scans(path[-1].get("FLMHUnknownScans")))
    ring = keyboards[0] if len(keyboards) == 1 else None
    checks = {}

    def check(name, ok, hint, **evidence):
        checks[name] = dict(ok=ok, hint="" if ok else hint, **evidence)

    check("legacy", bool(bundles) and not legacy, "核对测试盘 Kernel/Add 及内嵌 Voodoo 插件。", legacy_active=legacy)
    pad = "org.hacktion.FLMHTouchpad" in bundles
    check("touchpad", pad and surfaces == [dict(vendor=1452, product=641, width=11760, height=6959,
                                                multitouch_id=339738624, feature_mismatch=[])],
          "检查 LPSS/GPIO 独占、RESET、Feature 3/5 和 Apple MT2 接管链。", loaded=pad,
          surfaces=surfaces, feature_evidence="下游枚举及传感器属性，仅间接证据")
    diag, stats = inputs[0] if len(inputs) == 1 else (None, None)
    def counters(record, keys):
        return isinstance(record, dict) and all(type(record.get(k)) is int and
                                                0 <= record[k] < 2**64 for k in keys.split())
    check("FLMHDiag", counters(diag, "hid_state reset_done hid_desc_ok i2c_last_result power_state") and
          diag.get("step") == "streaming" and diag.get("failure") == "" and
          diag["hid_state"] == diag["power_state"] == 2 and diag["i2c_last_result"] == 0 and
          diag["reset_done"] == diag["hid_desc_ok"] == 1,
          "检查 LPSS 启动、描述符和 RESET。", snapshot=diag)
    check("FLMHStats", counters(stats, "feature_set_count feature_get_count input_frames_sent "
          "input_frames_failed raw_active_frames nonempty_frames decode_fail_frames "
          "typing_suppressed_frames timeout_releases") and
          min(stats["feature_set_count"], stats["feature_get_count"]) > 0 and
          stats["input_frames_failed"] == stats["decode_fail_frames"] == 0,
          "检查 Feature 协商、解码和投递。", snapshot=stats)
    keyboard = "org.hacktion.FLMHKeyboard" in bundles
    check("keyboard", keyboard and ring is not None, "检查 PS2VIS、PS2K/PNP0303、Set1 提供者及诊断环。",
          loaded=keyboard, bound=len(keyboards), FLMHUnknownScans=ring)
    check("ssdt_health", CORE <= classes, "复核四表、固件重命名及缺失设备的驱动。", missing=sorted(CORE-classes))
    missing = sorted({"io.github.yusufklncc.IntelXe", "io.github.yusufklncc.IntelXeFB"} - bundles)
    services = sorted({"IntelXe", "IntelXeFramebuffer"} - classes)
    check("graphics", not missing and not services, "恢复现役图形驱动和依赖。", missing=missing, services_missing=services)
    check("gpu_faults", REQUIRED_COUNTERS <= before.keys() and before == after,
          "检查 IntelXe 计数器是否可读、重置或新增故障，异常时回原盘。", before=before, after=after)
    status = "PASS" if all(c["ok"] for c in checks.values()) else "FAIL"
    return dict(status="LEGACY_BOOT_DETECTED" if legacy else status, checks=checks)


def collect(evaluator=evaluate):
    loaded = run("/usr/bin/kmutil", "showloaded").decode()
    before = gpu_sample()
    start = time.monotonic()
    root = plistlib.loads(run("/usr/sbin/ioreg", "-a", "-l", "-p", "IOService"))
    time.sleep(max(0, 2 - (time.monotonic()-start)))
    report = evaluator(loaded, root, before, gpu_sample())
    report["sample_seconds"] = round(time.monotonic()-start, 2)
    return report


def main(collector=collect):
    try:
        report = collector()
    except (OSError, ValueError, subprocess.SubprocessError, plistlib.InvalidFileException, ExpatError) as exc:
        report = dict(status="FAIL", error=str(exc), checks={})
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print(report["status"], report.get("error", ""), file=sys.stderr)
    for name, item in report["checks"].items():
        print("✓" if item["ok"] else "✗", name, *item.get("legacy_active", []),
              *item.get("missing", []), item["hint"], file=sys.stderr)
        ring = item.get("FLMHUnknownScans")
        if ring:
            print(f'Fn 未知码累计 {ring["total"]}，覆盖 {ring["overwritten"]}', file=sys.stderr)
            for e in ring["events"]:
                print(f'  #{e["index"]} {e["source"]} {e["raw"]} {e["action"]}', file=sys.stderr)
    return EXIT[report["status"]]


if __name__ == "__main__":
    sys.exit(main())
