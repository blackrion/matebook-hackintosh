#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only comparison of explicit OpenCore files with a tier review package."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import sys
from xml.parsers.expat import ExpatError

if __name__ == "__main__":
    sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acpi.verify_minimal_set import REQUIRED, ROLLBACK
from usb_manifest.stage_tier3_usb import WARNING
from usb_manifest.verify_stack_bundle import PACKAGES, diagnostic_keys, require

KEEP = {"IntelXe": "io.github.yusufklncc.IntelXe", "IntelXeFB": "io.github.yusufklncc.IntelXeFB",
        "FLMHPlatform": "com.flmh.FLMHPlatform"}
GROUPS = ("input", "platform", "kext")
TABLES = {"SSDT-"+name+".aml" for name in REQUIRED}
OFF = {"SSDT-"+name+".aml" for name in ROLLBACK}
ERRORS = (OSError, ValueError, KeyError, TypeError, AttributeError, plistlib.InvalidFileException,
          ExpatError, OverflowError, IndexError)


def parts(name):
    items = name.replace("\\", "/").split("/")
    require(all(i not in ("", ".", "..") and ":" not in i for i in items), f"非法路径 {name}")
    return items


def read(root, name):
    path = root
    for part in parts(name):
        path /= part
        require(not path.is_symlink(), f"拒绝符号链接 {path}")
    require(path.is_file(), f"缺少文件 {path}")
    return path.read_bytes()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def review(stage, tier):
    sums = {}
    for line in read(stage, "SHA256SUMS").decode().splitlines():
        digest, name = line.split("  ", 1)
        require(name not in sums and sha(read(stage, name)) == digest, "审查包 SHA-256 "+name)
        sums[name] = digest
    filename = f"TIER{tier}_MANIFEST.json"
    data = read(stage, filename)
    require(sums.get(filename) == sha(data), "清单未校验")
    plan = json.loads(data)
    expected = {k for group in GROUPS[:tier] for k in PACKAGES[group] if k.endswith(".kext")}
    require(plan["tier"] == tier and set(plan["kernel_enable"]) == expected and
            set(plan["acpi_enable"]) == TABLES and set(plan["acpi_disable"]) == OFF,
            "分档清单不一致")
    for item in expected:
        name = f"Kexts/{item}/Contents/MacOS/{Path(item).stem}"
        require(name in sums, "未校验 "+name)
        diagnostic_keys(stage/name)
    return plan, sums


def enabled(config, section, key):
    rows = config[section]["Add"]
    require(isinstance(rows, list), section+"/Add 不是数组")
    result = {}
    seen = set()
    for i, row in enumerate(rows):
        require(type(row["Enabled"]) is bool, f"{section}/Add[{i}] Enabled 不是布尔值")
        if row["Enabled"]:
            name = "/".join(parts(row[key]))
            require(name.casefold() not in seen, f"重复 {key} {name}")
            seen.add(name.casefold())
            result[name] = row
    return result


def conflict(tier, name):
    patterns = [r"VoodooI2C.*", "VoodooInput", r"VoodooPS2.*", r"voodoo\.driver\.PS2.*"]
    patterns.append("FLMHPlatformNative" if tier == 1 else "FLMHPlatform")
    if tier >= 2:
        patterns.append("VoodooGPIO")  # Same gate as verify_tier2_live.
    if tier == 3:
        patterns.extend(["IntelXe", "IntelXeFB", "NMX.*", "NVRM.*"])
    else:
        patterns.extend(["XeGraphics", "XeFramebuffer"])
    return re.search(r"(?:^|\.)(?:"+"|".join(patterns)+r")(?:\.|$)", name, re.I)


def kernel_version(value, default):
    if value == "":
        return default
    require(re.fullmatch(r"\d+\.\d+\.\d+", value), "无效内核版本")
    return tuple(map(int, value.split(".")))


def inspect_kext(root, name, row, native, sums, tier):
    require(not any(conflict(tier, Path(p).stem) for p in name.split("/")), "冲突驱动 "+name)
    prefix = "Kexts/"+name+"/"
    plist = row["PlistPath"].replace("\\", "/")
    data = read(root, prefix+plist)
    info = plistlib.loads(data)
    ident = info["CFBundleIdentifier"]
    require(ident and not conflict(tier, ident), "冲突 BundleID "+ident)
    exe = row["ExecutablePath"].replace("\\", "/")
    binary = read(root, prefix+exe) if exe else b""
    if name in native or name.removesuffix(".kext") in KEEP:
        version = (25, 6, 0)  # Darwin on 25G342
        require(row["Arch"] in ("Any", "x86_64") and
                kernel_version(row.get("MinKernel", ""), (0,)) <= version <=
                kernel_version(row.get("MaxKernel", ""), (999,)), "目标系统无法加载 "+name)
        stem = Path(name).stem
        require(plist == "Contents/Info.plist" and binary and
                exe == "Contents/MacOS/"+info["CFBundleExecutable"], "可执行路径错误 "+name)
        if name in native:
            require(ident == "org.hacktion."+stem and exe == "Contents/MacOS/"+stem and
                    row["Arch"] == native[name]["Arch"] == "x86_64",
                    "原生标识或架构错误 "+name)
            for path, payload in ((plist, data), (exe, binary)):
                require(sums.get(prefix+path) == sha(payload), "SHA-256 "+prefix+path)
        else:
            require(ident == KEEP[stem], "现役驱动标识错误 "+name)
    deps = info.get("OSBundleLibraries", {})
    require(isinstance(deps, dict), "无效 OSBundleLibraries "+name)
    return ident, deps


def audit(tier, config, root, stage, checks):
    plan, sums = review(stage, tier)
    checks.append((True, f"Tier {tier} 审查包 SHA-256"))
    require(config.is_file(), f"缺少文件 {config}")
    oc = plistlib.loads(config.read_bytes())
    if tier >= 2:
        apple = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
        for guid, values in oc.get("NVRAM", {}).get("Add", {}).items():
            if guid.upper() == apple:
                args = values.get("boot-args", "")
                require(isinstance(args, str), "boot-args 格式错误")
                conflicts = [arg for arg in args.split() if arg.split("=")[0].lower()
                             in ("-flmhpm", "flmhpmepp", "flmhpmeppbat")]
                checks.append((not conflicts, "旧平台 boot-args " + " ".join(conflicts)))
    acpi = enabled(oc, "ACPI", "Path")
    for name in sorted(TABLES):
        try:
            require(name in acpi, "未启用 "+name)
            path = "ACPI/"+name
            require(sha(read(root, path)) == sums.get(path) == plan["acpi_enable"][name],
                    "SHA-256 "+path)
            checks.append((True, path))
        except ERRORS as exc:
            checks.append((False, str(exc)))
    active = {Path(p).name.casefold() for p in acpi}
    for path in acpi:
        if path not in TABLES and Path(path).name.casefold() in {n.casefold() for n in TABLES}:
            checks.append((False, "重复 SSDT "+path))
    for name in sorted(OFF):
        checks.append((name.casefold() not in active, "要求停用 "+name))

    rows = enabled(oc, "Kernel", "BundlePath")
    native = plan["kernel_enable"]
    keep = {1: KEEP, 2: ("IntelXe", "IntelXeFB"), 3: ()}[tier]
    for name in [*native, *(k+".kext" for k in keep)]:
        checks.append((name in rows, "要求启用 "+name))
    checks.append(([k for k in rows if k in native] == list(native),
                   "原生加载顺序 " + " → ".join(native)))
    loaded = set()
    for name, row in rows.items():
        try:
            ident, deps = inspect_kext(root, name, row, native, sums, tier)
            require(ident not in loaded, "重复 BundleID "+ident)
            for dep in deps:
                require(dep.startswith("com.apple.") or dep in loaded, "依赖缺失或顺序错误 "+dep)
            loaded.add(ident)
            checks.append((True, name+" "+ident))
        except ERRORS as exc:
            checks.append((False, f"{name} {exc}"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--tier", required=True, type=int, choices=(1, 2, 3))
    for key in ("config", "efi-root", "stage-dir"):
        parser.add_argument("--"+key, required=True, type=Path)
    args = parser.parse_args()
    checks = []
    warnings = [WARNING] if args.tier == 3 else []
    for warning in warnings:
        print(warning, file=sys.stderr)
    try:
        audit(args.tier, args.config, args.efi_root, args.stage_dir, checks)
    except ERRORS as exc:
        checks.append((False, str(exc)))
    for ok, message in checks:
        line = ("[PASS] " if ok else "[FAIL] ")+message
        if sys.stderr.isatty():
            line = ("\033[32m" if ok else "\033[31m")+line+"\033[0m"
        print(line, file=sys.stderr)
    valid = all(ok for ok, _ in checks)
    print(json.dumps(dict(tier=args.tier, valid=valid, warnings=warnings,
                          checks=[dict(ok=ok, message=m) for ok, m in checks]), ensure_ascii=False))
    return int(not valid)


if __name__ == "__main__":
    sys.exit(main())
