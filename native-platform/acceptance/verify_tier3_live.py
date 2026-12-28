#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only native stack snapshot. No rendering or media submission."""
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import verify_tier2_live as tier2
from acceptance.verify_tier2_live import base, check

OLD = re.compile(r"(?:^|\.)(?:IntelXe(?:FB)?|NMX\w*|NVRM\w*)(?:\.|$)", re.I)
FAULTS = {"XeGraphics": "dispatch_faults missed_irq fallback_wakeups hang reset banned_clients",
          "XeFramebuffer": "vbl_miss steady_miss late_prod late_flip"}
OTHER = {"XeGraphics": "tlb_rt_us rc6_transitions mc6_transitions",
         "XeFramebuffer": "psr2_entries fbc_active bpc10_active intervals jitter_ns"}


def diagnostic(name, record):
    if not isinstance(record, dict):
        return False
    keys = ("pci_command pci_pmcsr_before pci_pmcsr gmd_id fw_gt0_ok fw_gt1_ok guc_stage "
            "ggtt_ok irq_mode wake_count" if name == "XeGraphics" else
            "graphics_bound gop_base_hi gop_base_lo gop_width gop_height gop_stride bpc vbl_enabled pipe_active mode_id depth_index pixel_format refresh_hz")
    if not all(tier2.bounded(record.get(k), 0, 0xffffffff) for k in ("step failure "+keys).split()):
        return False
    d = record
    if d["step"] not in (9, 11) or d["failure"]:
        return False
    if name == "XeGraphics":
        return (max(d["pci_command"], d["pci_pmcsr_before"], d["pci_pmcsr"]) < 0xffff and
                d["pci_command"] & 6 == 6 and d["pci_pmcsr"] & 3 == 0 and
                0 < d["gmd_id"] < 0xffffffff and d["guc_stage"] == 4 and
                d["fw_gt0_ok"] == d["fw_gt1_ok"] == d["ggtt_ok"] == 1 and d["irq_mode"] in (1, 2))
    return (d["graphics_bound"] == d["vbl_enabled"] == d["pipe_active"] == 1 and
            d["mode_id"] == d["depth_index"] == 1 and d["refresh_hz"] == 120 and
            d["pixel_format"] == 0x52473130 and d["gop_base_hi"] == 0 and d["gop_width"] == 2880 and d["gop_height"] == 1920 and
            d["gop_stride"] >= 2880*4 and d["gop_stride"] % 64 == 0 and d["bpc"] == 10)


def probe():
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"probe"
        base.run("/usr/bin/clang", "-fobjc-arc", "-Wno-deprecated-declarations",
                 Path(__file__).with_name("display_metal.m"), "-framework", "Foundation",
                 "-framework", "Metal", "-framework", "CoreGraphics", "-o", exe)
        return json.loads(base.run(exe))


def evaluate(loaded, root, display):
    checks, bundles = tier2.common(loaded, root, {}, {}, OLD)
    del checks["graphics"], checks["gpu_faults"]
    services = {}
    for name, faults in FAULTS.items():
        nodes = [p[-1] for p in base.walk(root) if p[-1].get("IOObjectClass") == name]
        service = services[name] = nodes[0] if len(nodes) == 1 else {}
        check(checks, name, "org.hacktion."+name in bundles and service,
              "检查 Kext 加载及唯一服务。", services=len(nodes))
        diag = service.get(name+"Diag")
        check(checks, name+"Diag", diagnostic(name, diag),
              "核对服务的启动或恢复快照，不能用 PCI 上残留的副本代替。", snapshot=diag)
        bank = service.get("XeCounters", {})
        if not isinstance(bank, dict):
            bank = {}
        values = {key: bank.get(key) for key in (faults+" "+OTHER[name]).split()}
        check(checks, "XeCounters" if name == "XeGraphics" else "FbCounters",
              all(tier2.bounded(v, 0, 2**64-1) for v in values.values()) and
              all(values[k] == 0 for k in faults.split()), "检查计数器缺项及非零故障。", values=values)
    gpu = services["XeGraphics"]
    check(checks, "IOAccelerator", gpu.get("IOMatchCategory") == "IOAccelerator" and
          gpu.get("MetalPluginName") == "XeMTLDriver", "核对加速器注册与插件。")
    rid = gpu.get("IORegistryEntryID")
    check(checks, "metal", tier2.bounded(rid, 1, 2**64-1) and display.get("registryID") == rid
          and display.get("name"), "核对默认 Metal 设备与 XeGraphics ID。", probe=display)
    hz = display.get("hz")
    internal = any(p[-1].get("IOObjectClass") == "AppleBacklightDisplay" and
                   any(n is services["XeFramebuffer"] for n in p) for p in base.walk(root))
    check(checks, "mode", internal and display.get("width") == 2880 and
          display.get("height") == 1920 and type(hz) in (int, float) and abs(hz-120) <= 0.1 and
          display.get("encoding") in ("--BBBBBBBBBBGGGGGGGGGGRRRRRRRRRR", "--RRRRRRRRRRGGGGGGGGGGBBBBBBBBBB"),
          "核对内屏 2880×1920、120 Hz 和 10-bit RGB。")
    return tier2.finish(checks)


def collect():
    loaded = base.run("/usr/bin/kmutil", "showloaded").decode()
    root = plistlib.loads(base.run("/usr/sbin/ioreg", "-a", "-l", "-p", "IOService"))
    try:
        display = probe()
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        display = dict(error=str(exc))
    return evaluate(loaded, root, display)


if __name__ == "__main__":
    sys.exit(base.main(collect))
