#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tier 1 input and graphics checks plus native platform telemetry."""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import verify_tier1_live as base


def bounded(value, low, high):
    return type(value) is int and low <= value <= high


def check(checks, name, ok, hint, **details):
    checks[name] = dict(ok=bool(ok), hint="" if ok else hint, **details)


def finish(checks):
    status = "PASS" if all(item["ok"] for item in checks.values()) else "FAIL"
    if checks["legacy"]["legacy_active"]:
        status = "LEGACY_BOOT_DETECTED"
    return dict(status=status, checks=checks)


def common(loaded, root, before, after, graphics=None):
    checks = base.evaluate(loaded, root, before, after)["checks"]
    bundles = set(re.findall(r"([\w.-]+\.[\w.-]+)\s+\(", loaded))
    old = sorted(b for b in bundles if base.LEGACY.search(b) or b.endswith((".FLMHPlatform", ".VoodooGPIO"))
                 or (graphics and graphics.search(b)))
    check(checks, "legacy", bundles and not old, "核对旧驱动及内嵌插件。", legacy_active=old)
    paths = [p for p in base.walk(root) if p[-1].get("IOObjectClass") == "FLMHPlatformNative"]
    node = paths[0][-1] if len(paths) == 1 else {}
    provider = paths[0][-2] if len(paths) == 1 and len(paths[0]) > 1 else {}
    check(checks, "platform", "org.hacktion.FLMHPlatformNative" in bundles and node,
          "检查平台加载和唯一服务。", services=len(paths))
    topology = [node.get("CPUID"+k) for k in ("PCores", "ECores", "Threads")]
    check(checks, "cpuid", topology == [4, 8, 16], "检查逐核 CPUID 拓扑。", counts=topology)
    ac = provider.get("ExternalConnected")
    expected = (32 if node.get("FLMHInteractive") is True else 48) if ac else 128
    check(checks, "hwp", type(ac) is bool and node.get("ExternalConnected") is ac and
          node.get("HWPVerified") is True and node.get("AppliedEPP") == expected and
          node.get("PolicyValid") is True and node.get("RestorePending") is False,
          "核对供电源、HWP 和 EPP。", ExternalConnected=ac, AppliedEPP=node.get("AppliedEPP"))
    for key, high in (("PackageThermalDelta", 127), ("Fan0RPM", 65535), ("Fan1RPM", 65535),
                      ("KeyboardBacklightLevel", 2)):
        ok = bounded(node.get(key), 0, high)
        if key == "KeyboardBacklightLevel":
            ok = ok and node.get("BacklightRestoreFailed") is False
        check(checks, key, ok, "检查板级读数或恢复失败。", value=node.get(key))
    temp = node.get("BatteryDeciKelvin")
    absent = bool(node) and temp in (None, 0xffffffff)
    check(checks, "BatteryDeciKelvin", absent or bounded(temp, 2331, 3731),
          "检查电池温度范围。", value=temp, state="expected_absent_without_btmp" if absent else ("reported" if temp is not None else "missing"))
    if "FLMHPlatformDiag" in node:
        diag = node["FLMHPlatformDiag"]
        required = ("step failure wake_count ac_power interactive cpuid_model core_topology "
                    "hwp_enabled epp_before epp_after pkg_temp_c acpi_temp_ok acpi_fan_ok "
                    "acpi_kbd_bl_ok kbd_bl_level acpi_error last_failure").split()
        ok = (isinstance(diag, dict) and all(bounded(diag.get(k), 0, 0xffffffff) for k in required)
              and diag["step"] in (1, 2, 4, 5) and diag["failure"] == (32 if absent else 0)
              and type(ac) is bool and diag["ac_power"] == int(ac)
              and diag["interactive"] == int(expected == 32)
              and diag["cpuid_model"] == 0xaa and diag["core_topology"] == 0x040810
              and diag["hwp_enabled"] == 1 and diag["epp_after"] == expected
              and diag["epp_before"] <= 255 and diag["pkg_temp_c"] <= 125
              and diag["acpi_temp_ok"] == int(not absent)
              and diag["acpi_error"] in ((0, 1) if absent else (0,))
              and diag["acpi_fan_ok"] == diag["acpi_kbd_bl_ok"] == 1
              and diag["kbd_bl_level"] == node.get("KeyboardBacklightLevel"))
        check(checks, "FLMHPlatformDiag", ok, "检查采样完成状态、逐核 EPP 和 ACPI 错误。", snapshot=diag)
    return checks, bundles


def evaluate(loaded, root, before, after):
    return finish(common(loaded, root, before, after)[0])


if __name__ == "__main__":
    sys.exit(base.main(lambda: base.collect(evaluate)))
