# SPDX-License-Identifier: MIT
"""Offline review only. No volume discovery or deployable OpenCore config."""
import hashlib
import json
from pathlib import Path
import plistlib
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acpi.verify_minimal_set import audit
from scripts.ledger import rules
from scripts.output import BASE, publish
from usb_manifest.boot_plan import ledger, USERSPACE, TIERS
from usb_manifest.verify_stack_bundle import PACKAGES, SOURCE_ONLY, inspect, locate, manifest, require

# Stable review priority for independent providers, not invented linkage.
ORDER = ("XeGraphics", "XeFramebuffer", "FLMHTouchpad", "FLMHKeyboard", "FLMHPlatformNative")
REVIEW = [
    "只审阅独立测试 U 盘方案，确认回退介质和独立输入可用。禁止直接引导。",
    "复核固件重命名、四表外部符号、背光及八表停用风险。",
    "重新核验包摘要、签名和系统信任。用户态 Bundle 单独审查自动发现。",
    "五个 START=0 均拒绝启动。实验包必须单独复核，保留现役平台职责。",
    "逐项验证显示、输入、供电和睡醒交接后再决定旧栈退场。"
]


def ordered(graph):
    result = []
    while len(result) < len(graph):
        ready = next((key for key, deps in graph.items() if key not in result and deps.issubset(result)), None)
        require(ready is not None, "cycle or unresolved dependency")
        result.append(ready)
    return result


def topology(rows):
    ids = {r["id"] for r in rows}
    require(len(ids) == len(rows), "duplicate BundleID")
    kexts = {r["id"]: r for r in rows if r["item"].endswith(".kext")}
    graph = {key: {d for d in row["libraries"] if not d.startswith("com.apple.")}
             for key, row in kexts.items()}
    return [kexts[key] for key in ordered(graph)]


def packages(tmp):
    ids, matches, rows = set(), set(), []
    for group in ("kext", "input", "platform", "media"):
        root = locate(group, tmp)
        digest = inspect(root, group, ids, matches)
        for item in PACKAGES[group]:
            folder = root/item/"Contents"
            info = plistlib.loads((folder/"Info.plist").read_bytes())
            binary = folder/"MacOS"/Path(item).stem
            rows.append(dict(item=item, id=info["CFBundleIdentifier"], libraries=info.get("OSBundleLibraries", {}),
                             stage=str(root), manifest_sha256=digest,
                             executable_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                             start=0 if item.endswith(".kext") else None))
        require(manifest(root, group) == digest, "stage changed during audit")
    return rows


def plan(tmp=Path("/tmp")):
    require(not SOURCE_ONLY, "KDK required")
    tables = audit()
    require(tables["valid"], str(tables["errors"]))
    edges = {name: set() for name in tables["kept"]}
    for edge in tables["edges"]:
        edges[edge["consumer"]].add(edge["provider"])
    rows = packages(tmp)
    kernel = topology(rows)
    require(tuple(Path(r["item"]).stem for r in kernel) == ORDER, "unexpected kernel order")
    return dict(target="FLMH-XX-PCB 125H 8086:7D55 25G342", boot_allowed=False, live_boot_verified=False,
                acpi_keep=["SSDT-"+k+".aml" for k in ordered(edges)],
                acpi_disable=["SSDT-"+k+".aml" for k in tables["removed"]],
                firmware_required=tables["firmware_required"], firmware_verified=False,
                disable_after_handoff=[r for r in ledger(rules()) if r["group"] == "A"],
                kernel_order=kernel, userspace=[r for r in rows if r["item"].endswith(".bundle")],
                userspace_mapping=USERSPACE, owner_review=REVIEW, tiers=TIERS)


def render(data):
    lines = ["# 独立 U 盘离线蓝图 · "+data["target"], "**禁止引导 · live_boot_verified=false**",
             "## 分阶段独立 U 盘实验", *data["tiers"], "## ACPI/Add", "保留 "+", ".join(data["acpi_keep"]), "",
             "停用 C 类 "+", ".join(data["acpi_disable"]), "## 接管验收后停用"]
    for row in data["disable_after_handoff"]:
        lines.append("- {bundle_id} → {replacement} · {check}".format(**row))
    lines.append("## Kernel/Add 候选顺序（独立项按审阅优先级排列）")
    for index, row in enumerate(data["kernel_order"], 1):
        lines.append(f'{index}. {row["item"]} · START=0 · '+", ".join(row["libraries"]))
    lines.append("## 用户态（禁止注入 Kernel/Add）")
    lines.extend(f"- {old} → {new}" for old, new in data["userspace_mapping"].items())
    lines.append("## 机主复核")
    lines.extend("- [ ] "+item for item in data["owner_review"])
    return "\n".join(lines)+"\n"


if __name__ == "__main__":
    try:
        data = plan()
        markdown = render(data)
    except Exception:
        publish(BASE/"OC_NATIVE_USB_DIFF.json", '{"boot_allowed":false,"status":"failed"}\n')
        publish(BASE/"OC_NATIVE_USB_DIFF.md", "# 校验失败，禁止引导\n")
        raise
    publish(BASE/"OC_NATIVE_USB_DIFF.json", json.dumps(data, ensure_ascii=False, indent=2)+"\n")
    publish(BASE/"OC_NATIVE_USB_DIFF.md", markdown)
