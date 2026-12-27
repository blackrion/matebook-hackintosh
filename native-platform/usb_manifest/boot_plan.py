# SPDX-License-Identifier: MIT
"""Review inventory only. No volume discovery and no config.plist output."""
from collections import Counter
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
from acpi.verify_minimal_set import audit
from scripts.ledger import rules
from scripts.output import BASE, publish
from scripts.verify_native_all import module, SCRIPTS
from usb_manifest.verify_stack_bundle import LIMITS, locate, require

GATES = {
    "platform": ("flmh-trim/FLMHPlatformNative.cpp", "FLMH_NATIVE_ALLOW_START"),
    "input": ("kext/FLMHTouchpad.cpp", "FLMH_INPUT_ALLOW_START"),
    "kext": ("abi/25G342/Gate.hpp", "XE_ALLOW_LIVE_HW_START"),
}
BOUNDARY = dict(LIMITS, platform="仅 EPP 提案，缺可信拓扑提供方、EC、传感器和键盘交接",
                metal="编译器不注入 OpenCore，待原生 GPU 跨进程和图像验收")
PAIRS = {
    "IntelXe": "XeGraphics.kext", "NMXAccel": "XeGraphics.kext",
    "NMXAGDC": "XeFramebuffer.kext (AGDC)", "IntelXeFB": "XeFramebuffer.kext",
    "FLMHPlatform": "FLMHPlatformNative.kext 只覆盖部分策略，禁止整包撤除",
    "PS2Controller": "缺原生键盘传输", "PS2Keyboard": "缺原生键盘与背光",
    "VoodooInput": "AppleMultitouchTrackpadHIDEventDriver 待绑定",
    **{name: "FLMHTouchpad.kext 待硬件验证" for name in
       ("VoodooGPIO", "VoodooI2C", "VoodooI2CServices", "VoodooI2CHID")},
}
USERSPACE = {"NVMTLDriver.bundle": "XeMTLDriver.bundle + native-metal",
             "旧 VideoToolbox / FFmpeg 包装路径（未确认单独包名）": "XeVADriver.bundle"}
ACTIONS = {"A": "接管验收后停用", "B": "保留必要适配", "C": "单项对照后决定"}


def ledger(mapping):
    rows = []
    for key, (group, check) in mapping.items():
        if key.endswith(".dsl"):
            continue
        name = key.split(".")[-1]
        require(group != "A" or name in PAIRS, "unmapped retirement "+key)
        rows.append(dict(bundle_id=key, group=group, action=ACTIONS[group], check=check,
                         replacement=PAIRS.get(name, "无直接替换")))
    require(Counter(r["group"] for r in rows) == {"A":11,"B":9,"C":7}, "ledger drift")
    return rows


def gates(group):
    result = module(group)
    result.update(boot_allowed=False, boundary=BOUNDARY[group], default_start=None, staged_start=None)
    if group in GATES:
        path, macro = GATES[group]
        source = (HERE.parent/("native-"+group)/path).read_text()
        values = re.findall(r"^#define\s+"+macro+r"\s+([01])\s*$", source, re.M)
        result["default_start"] = int(values[0]) if len(values)==1 else "unknown"
        if result["stage"]["status"] == "verified":
            first = (locate(group)/"REVIEW.txt").read_text().splitlines()
            match = re.search(r"START=([01])\b", first[0] if first else "")
            result["staged_start"] = int(match[1]) if match else "unknown"
    return result


def plan():
    tables = audit()
    require(tables["valid"], str(tables["errors"]))
    return dict(target="FLMH-XX-PCB 125H 8086:7D55 25G342", boot_allowed=False,
                owner_review=["只用独立测试 U 盘，确认回退介质和输入可用，禁止按本清单直接引导。",
                              "核实固件重命名、背光、匹配顺序与依赖，逐项签收后由机主决定。",
                              "用户态包单独审查签名、信任与自动发现，不加入 Kernel/Add。"],
                acpi=dict(add=["SSDT-"+k+".aml" for k in tables["kept"]],
                          exclude=["SSDT-"+k+".aml" for k in tables["removed"]],
                          firmware_verified=tables["firmware_verified"],
                          required=tables["firmware_required"]),
                kexts=ledger(rules()), userspace=USERSPACE,
                modules={k:gates(k) for k in SCRIPTS})


def render(p):
    rows = ["# OpenCore 隔离审阅 · "+p["target"], "", "**禁止引导，全部模块实机未签收。**",
            *p["owner_review"], "", "## ACPI/Add · 源码闭合，固件未验证",
            "候选 "+", ".join(p["acpi"]["add"]), "排除 "+", ".join(p["acpi"]["exclude"]),
            "", "## Kernel/Add · 退场顺序与前提", "|旧 ID|处置|候选|验收|", "|---|---|---|---|"]
    for r in p["kexts"]:
        rows.append("|{bundle_id}|{group} {action}|{replacement}|{check}|".format(**r))
    rows += ["", "## 用户态", *[f"- {a} → {b}" for a,b in p["userspace"].items()],
             "", "## 准入门禁", "START 依次为源码默认值和审阅包声明，未反汇编确认。"
             "None 表示不适用或无包。verified 仅表示本地清单散列通过。"]
    for name,m in p["modules"].items():
        kdk = " · KDK 声明 "+m["stage"].get("kdk_claim", "unknown") if name == "platform" else ""
        rows.append(f'- native-{name} · source={m["source"]} · {m["stage"]["status"]} · '
                    f'START={m["default_start"]}/{m["staged_start"]}{kdk} · {m["boundary"]}')
    return "\n".join(rows)+"\n"


if __name__ == "__main__":
    data = plan()
    publish(BASE/"NATIVE_USB_BOOT_PLAN.json", json.dumps(data, ensure_ascii=False, indent=2)+"\n")
    publish(BASE/"NATIVE_USB_BOOT_PLAN.md", render(data))
