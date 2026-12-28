#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only Tier 2 checks. 2a observes retirement, 2b through 2e enforce stage-specific gates."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import subprocess
from xml.parsers.expat import ExpatError
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import verify_tier1_live as base
from power import tsc_probe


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
    observed = node.get("ObservedEPP")
    check(checks, "hwp", type(ac) is bool and node.get("ExternalConnected") is ac and
          node.get("HWPVerified") is True and bounded(observed, 0, 255),
          "核对供电源和 HWP 只读探测。", ExternalConnected=ac, ObservedEPP=observed)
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
    diag = node.get("FLMHPlatformDiag")
    required = ("step failure wake_count ac_power package_epp_mask cpuid_model core_topology "
                "hwp_enabled epp_before epp_after pkg_temp_c acpi_temp_ok acpi_fan_ok "
                "acpi_kbd_bl_ok kbd_bl_level acpi_error last_failure").split()
    ok = (isinstance(diag, dict) and all(bounded(diag.get(k), 0, 0xffffffff) for k in required)
          and diag["step"] in (1, 2, 4, 5) and diag["failure"] == (32 if absent else 0)
          and type(ac) is bool and diag["ac_power"] == int(ac)
          and diag["package_epp_mask"] <= 0xffff
          and diag["cpuid_model"] == 0xaa and diag["core_topology"] == 0x040810
          and diag["hwp_enabled"] == 1 and diag["epp_after"] == observed
          and diag["epp_before"] == observed and diag["pkg_temp_c"] <= 125
          and diag["acpi_temp_ok"] == int(not absent)
          and diag["acpi_error"] in ((0, 1) if absent else (0,))
          and diag["acpi_fan_ok"] == diag["acpi_kbd_bl_ok"] == 1
          and diag["kbd_bl_level"] == node.get("KeyboardBacklightLevel"))
    check(checks, "FLMHPlatformDiag", ok, "检查采样完成状态、逐核 EPP 和 ACPI 错误。", snapshot=diag)
    return checks, bundles


STOCK = Path("/System/Library/Extensions/IOPlatformPluginFamily.kext/Contents/PlugIns/"
             "X86PlatformPlugin.kext/Contents/Resources/Mac-E1008331FDC96864.plist")
EXPECTED = {"kern.sched": "dualq", "hw.nperflevels": 2, "hw.perflevel0.physicalcpu": 4,
            "hw.perflevel0.logicalcpu": 8, "hw.perflevel1.physicalcpu": 8,
            "hw.perflevel1.logicalcpu": 8, "machdep.xcpm.mode": 1}
PLIST_ERRORS = (ValueError, plistlib.InvalidFileException, ExpatError)


def collect_deep(stage="2a"):
    errors = {}

    def sample(key, read):
        try:
            return read()
        except (OSError, subprocess.SubprocessError, *PLIST_ERRORS) as exc:
            errors[key] = str(exc)
            return None

    def sysctl(key):
        value = base.run("/usr/sbin/sysctl", "-n", key).decode().strip()
        if not value:
            return None  # single-level boots expose no perflevel1 counts
        return value if key == "kern.sched" else int(value)

    extra = {}
    if stage in ("2d", "2e"):
        extra["bootargs"] = sample("kern.bootargs", lambda: base.run(
            "/usr/sbin/sysctl", "-n", "kern.bootargs").decode())
        extra["nvme"] = sample("SPNVMeDataType", lambda: json.loads(base.run(
            "/usr/sbin/system_profiler", "SPNVMeDataType", "-json")))
    if stage == "2e":
        extra["tsc_monotonic"] = sample("tsc_monotonic", tsc_probe.sample)
    return dict(**extra, stock=sample("stock", lambda: plistlib.loads(STOCK.read_bytes())),
                acpi=sample("IOACPIPlane", lambda: plistlib.loads(
                    base.run("/usr/sbin/ioreg", "-alp", "IOACPIPlane"))),
                stats={key: sample(key, lambda: sysctl(key)) for key in EXPECTED}, errors=errors)


def hashes(node):
    profile = node.get("IOPlatformPowerProfile") if isinstance(node, dict) else None
    parts = profile.get("FrequencyVectors") if isinstance(profile, dict) else None
    if isinstance(parts, list) and parts and all(isinstance(v, bytes) and v for v in parts):
        return [hashlib.sha256(v).hexdigest() for v in parts]
    return None


def unique(nodes, key, value):
    matches = [n for n in nodes if n.get(key) == value]
    return matches[0] if len(matches) == 1 else {}


def vectors(probes, nodes, stock, drivers):
    live = hashes(unique(nodes, "IOObjectClass", "X86PlatformPlugin"))
    original = hashes(stock)
    payloads = {n["cf-frequency-data"] for n in nodes if isinstance(n.get("cf-frequency-data"), bytes)}
    injected = any("cf-frequency-data" in n for n in nodes)
    provider = None
    if len(payloads) == 1:
        try:
            provider = hashes(plistlib.loads(payloads.pop()))
        except PLIST_ERRORS:
            pass
    if not live or not original:
        state = "unavailable"
    elif live == original:
        state = "native_apple_stock"
    elif drivers["CPUFriend"] and live == provider:
        state = "patched_by_cpufriend"
    else:
        state = "nonstock_unknown"
    retired = (state == "native_apple_stock" and not drivers["CPUFriend"]
               and not drivers["CPUFriendDataProvider"] and not injected)
    check(probes, "xcpm_native_vectors", retired,
          "核对 CPUFriend、数据提供者和原版向量。", state=state, live_sha256=live,
          stock_sha256=original, provider_sha256=provider, cf_frequency_data=injected,
          stock_path=str(STOCK), retired=retired)


def retirement(probes, nodes, acpi, stage):
    devices = [p[-1] for p in base.walk(acpi)] if isinstance(acpi, dict) else []
    names = {n.get("IORegistryEntryName") for n in devices}
    lid = unique(devices, "IORegistryEntryName", "LID")
    button = unique(devices, "IORegistryEntryName", "PWRB")
    usb = unique(devices, "IORegistryEntryName", "USBX").get("device-properties", {})
    if not isinstance(usb, dict):
        usb = {}
    gpio = unique(devices, "IORegistryEntryName", "GPI0").get("name") == b"INTC1083\0"
    pci = unique(nodes, "IORegistryEntryName", "I2C0")
    direct = (pci.get("IOObjectClass") == "IOPCIDevice" and pci.get("IORegistryEntryLocation") == "15"
              and any(c.get("IOObjectClass") == "FLMHLpss" for c in pci.get("IORegistryEntryChildren", [])))
    pm = unique(nodes, "IOObjectClass", "IOPMrootDomain")
    platform = unique(nodes, "IOObjectClass", "FLMHPlatformNative")
    temp = platform.get("BatteryDeciKelvin")
    clamshell = {k: pm.get(k) for k in ("AppleClamshellState", "AppleClamshellCausesSleep")}
    wake = {k: lid.get(k) for k in ("acpi-wake-gpe", "acpi-wake-s0-gpe")}
    power = button.get("acpi-wake-type")
    tpdx = "TPDX" in names if devices else None
    supplies = {k: usb.get(k) for k in ("kUSBSleepPowerSupply", "kUSBWakePowerSupply",
                                        "kUSBSleepPortCurrentLimit", "kUSBWakePortCurrentLimit")}
    if stage in ("2d", "2e"):
        # FTSCOFF clears TPLT on Darwin. Verify the observable effect only.
        touch = unique(devices, "IORegistryEntryName", "TPL1")
        hid = touch.get("name")
        check(probes, "ftsc_off_retirement", hid in (b"FTSC1000\0", "FTSC1000"),
              "需见唯一 TPL1/FTSC1000，缺失时无法确认屏蔽解除。",
              TPL1="TPL1" in names, evidence="enumeration_only")
    ok = (direct and gpio and tpdx is False and (stage in ("2d", "2e") or "TPL1" not in names)
          and "EC" in names and
          bounded(temp, 2331, 3731) and all(type(v) is bool for v in clamshell.values()) and
          all(v == 0x6e for v in wake.values()) and bounded(power, 1, 1) and
          list(supplies.values()) == [5100, 5100, 2100, 2100])
    check(probes, "c_ssdt_retirement", ok, "核对 TPDX 退场及保留表的温度、唤醒与 USB 属性。",
          I2C0_Lpss=direct, INTC1083=gpio, TPDX=tpdx, TPL1="TPL1" in names, EC="EC" in names, USBX=supplies,
          BatteryDeciKelvin=temp, LID=wake, PWRB_wake_type=power, DEEPIDLE="unobservable",
          **clamshell)


def tier2d(probes, nodes, evidence, drivers):
    args = (evidence.get("bootargs") or "").split()
    values = [arg.partition("=")[2] for arg in args if arg.partition("=")[0] == "hcpower"]
    check(probes, "hcpower", values == ["2,2"], "核对唯一 hcpower=2,2。",
          value=values[0] if len(values) == 1 else None, occurrences=len(values))

    controllers = [n for n in nodes if n.get("IOObjectClass") == "IONVMeController"]
    profile = evidence.get("nvme")
    groups = profile.get("SPNVMeDataType") if isinstance(profile, dict) else None
    disks = [disk for group in (groups if isinstance(groups, list) else [])
             if isinstance(group, dict) and isinstance(group.get("_items"), list)
             for disk in group["_items"] if isinstance(disk, dict)
             and re.match(r"^WD PC SN740(?: |$)", str(disk.get("device_model")))]
    disk = disks[0] if len(disks) == 1 else {}
    model = disk.get("device_model")
    controller = unique(controllers, "Model Number", model) if model else {}
    smart, speed, width = (disk.get(k) for k in ("smart_status", "spnvme_linkspeed", "spnvme_linkwidth"))
    ok = (not drivers["NVMeFix"] and controller and smart == "Verified"
          and speed in ("16 GT/s", "16.0 GT/s") and width == "x4")
    check(probes, "nvme_retirement", ok, "检查 NVMeFix 退场、SN740 原生控制器、SMART 和 Gen4 x4。",
          NVMeFix=drivers["NVMeFix"], IONVMeController=bool(controller), model=model,
          smart=smart, speed=speed, width=width)


def evaluate(loaded, root, before, after, stage="2a", evidence=None,
             expect_backlight=None, wake_after=None):
    checks, bundles = common(loaded, root, before, after)
    if stage not in ("2a", "2b", "2c", "2d", "2e"):
        raise ValueError("未知验收阶段")
    if expect_backlight is not None or wake_after is not None:
        diag = checks["FLMHPlatformDiag"]["snapshot"] or {}
        count = diag.get("wake_count") if isinstance(diag, dict) else None
        level = checks["KeyboardBacklightLevel"]["value"]
        ok = (checks["KeyboardBacklightLevel"]["ok"] and checks["FLMHPlatformDiag"]["ok"]
              and (expect_backlight is None or level == expect_backlight)
              and (wake_after is None or (bounded(wake_after, 0, 0xffffffff)
                   and bounded(count, wake_after + 1, 0xffffffff))))
        check(checks, "backlight_observation", ok, "检查档位回读、恢复标志和同次启动唤醒次数。",
              level=level, expected=expect_backlight, wake_count=count, wake_after=wake_after)
    if evidence is None:
        if stage != "2a":
            raise ValueError("需要实机深化证据")
        return finish(checks)
    nodes = [p[-1] for p in base.walk(root)]
    drivers = {name: any(b.endswith("."+name) for b in bundles)
               for name in ("CPUFriend", "CPUFriendDataProvider", "IntelHybridCores",
                            "CpuTscSync", "NVMeFix", "S0ixStandby")}
    probes = {}
    vectors(probes, nodes, evidence["stock"], drivers)
    stats = evidence["stats"]
    topology = stats == EXPECTED and checks["cpuid"]["ok"]
    independent = topology and not drivers["IntelHybridCores"] and probes["xcpm_native_vectors"]["ok"]
    check(probes, "hybrid_sched_status", topology and drivers["IntelHybridCores"] == (stage != "2c")
          and drivers["CpuTscSync"] == (stage != "2e") and drivers["S0ixStandby"]
          and drivers["NVMeFix"] == (stage not in ("2d", "2e")),
          "核对双队列、4P+8E、XCPM 及本阶段保留驱动。", sysctl=stats, loaded=drivers,
          native_dualq_candidate=independent)
    retirement(probes, nodes, evidence["acpi"], stage)
    if stage in ("2d", "2e"):
        tier2d(probes, nodes, evidence, drivers)
    if stage == "2e":
        result = evidence.get("tsc_monotonic")
        check(probes, "tsc_monotonic", tsc_probe.passed(result),
              "核对跨线程时钟倒退及内核 TSC 日志。", **(result or {}))
    if stage != "2a":
        checks.update(probes)
    report = finish(checks)
    report.update(stage=stage, probe_errors=evidence["errors"])
    if stage == "2a":
        report["observations"] = probes
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", choices=("2a", "2b", "2c", "2d", "2e"), default="2a")
    parser.add_argument("--expect-backlight", type=int, choices=range(3), help="仅读取已发布的档位")
    parser.add_argument("--wake-after", type=int, help="同一次启动中，要求 wake_count 大于睡前值")
    args = parser.parse_args()
    sys.exit(base.main(lambda: base.collect(
        lambda *snapshot: evaluate(*snapshot, stage=args.stage, evidence=collect_deep(args.stage),
                                   expect_backlight=args.expect_backlight, wake_after=args.wake_after))))
