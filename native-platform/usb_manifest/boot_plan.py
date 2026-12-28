# SPDX-License-Identifier: MIT
"""Review inventory only. No volume discovery and no config.plist output."""
from collections import Counter
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
from acpi.verify_minimal_set import audit
from scripts.ledger import rules
from scripts.output import BASE, publish
from scripts.verify_native_all import module, SCRIPTS
from usb_manifest.verify_stack_bundle import LIMITS, GATES, default_start, require

BOUNDARY = dict(LIMITS,
                metal="编译器不注入 OpenCore，待原生 GPU 跨进程和图像验收")
TIERS = [
    "Tier 1 · 输入可独立试测。核对四张 SSDT、固件重命名及 LPSS 所有权，备好外接输入与回退盘。"
    "仅在测试盘用隔离 START=1 的 FLMHTouchpad / FLMHKeyboard 替换 VoodooI2C / VoodooPS2，避免双驱。"
    "Stage 4g 已内建 i8042，Phase A1 已支持 MT2 0x44。验证按键释放、多指、原生 HID 绑定、睡醒与回退。",
    "Tier 2 · 平台对照。保留现役 FLMHPlatform 的 EC、风扇、键盘背光职责，禁止整包删除。"
    "先隔离现役 EPP 与键盘背光写入方，再对比 FLMHPlatformNative 隔离包的逐核读回、AC/电池、温度差值及睡醒恢复。"
    "不能隔离写入方或恢复失败则停止，退回基线。",
    "Tier 3 · 图形与媒体待闭环。验证双 Kext 资源交接、AGDC、120 Hz 10-bit 翻页与睡醒、"
    "跨进程 IOSurface 同步、原生 Metal 像素与负载、沙盒 VideoToolbox 冷启自动发现和硬解长稳。",
]
PAIRS = {
    "IntelXe": "XeGraphics.kext", "NMXAccel": "XeGraphics.kext",
    "NMXAGDC": "XeFramebuffer.kext (AGDC)", "IntelXeFB": "XeFramebuffer.kext",
    "FLMHPlatform": "FLMHPlatformNative.kext 只覆盖部分策略，禁止整包撤除",
    "PS2Controller": "FLMHKeyboard.kext 内建 i8042 / FLMHSet1Provider", "PS2Keyboard": "FLMHKeyboard.kext 待验证键盘与背光",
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
        result["default_start"] = default_start(group)
        result["staged_start"] = result["stage"].get("staged_start")
    return result


def plan():
    tables = audit()
    require(tables["valid"], str(tables["errors"]))
    return dict(target="FLMH-XX-PCB 125H 8086:7D55 25G342", boot_allowed=False,
                tiers=TIERS, owner_review=["只用独立测试 U 盘，确认回退介质和输入可用，禁止按本清单直接引导。",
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
            *p["owner_review"], "", "## 分阶段独立 U 盘实验", *p["tiers"], "", "## ACPI/Add · 源码闭合，固件未验证",
            "候选 "+", ".join(p["acpi"]["add"]), "排除 "+", ".join(p["acpi"]["exclude"]),
            "", "## Kernel/Add · 退场顺序与前提", "|旧 ID|处置|候选|验收|", "|---|---|---|---|"]
    for r in p["kexts"]:
        rows.append("|{bundle_id}|{group} {action}|{replacement}|{check}|".format(**r))
    rows += ["", "## 用户态", *[f"- {a} → {b}" for a,b in p["userspace"].items()],
             "", "## 准入门禁", "START 依次为源码默认值和审阅包声明，另查二进制门禁。"
             "None 表示不适用或无包。verified 仅表示离线检查通过。"]
    for name,m in p["modules"].items():
        kdk = " · KDK 声明 "+m["stage"].get("kdk_claim", "unknown") if name == "platform" else ""
        rows.append(f'- native-{name} · source={m["source"]} · {m["stage"]["status"]} · '
                    f'START={m["default_start"]}/{m["staged_start"]}{kdk} · {m["boundary"]}')
    return "\n".join(rows)+"\n"


if __name__ == "__main__":
    data = plan()
    publish(BASE/"NATIVE_USB_BOOT_PLAN.json", json.dumps(data, ensure_ascii=False, indent=2)+"\n")
    publish(BASE/"NATIVE_USB_BOOT_PLAN.md", render(data))
