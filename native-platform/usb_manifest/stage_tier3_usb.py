#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline Tier 3 review only. Never load or execute staged binaries."""
from graphlib import TopologicalSorter
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
from xml.parsers.expat import ExpatError

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from usb_manifest import stage_tier1_usb as tier1, stage_tier2_usb as tier2
from usb_manifest.verify_stack_bundle import IMPORT_MAPS, KDK, diagnostic_keys, PACKAGES, command, inspect, locate, manifest, require

OUTPUT = Path("/tmp/native-tier3-usb-stage")
GRAPHICS = Path("/tmp/native-kext-usb-stage-isolated")
HEADER = "25G342 x86_64 · MateBook 14 2024 · 8086:7D55 · START=1"
WARNING = ("未签收，严禁用于主系统 EFI。XeGraphics / XeFramebuffer 尚未实机冷启签收。"
           "WebKit GPUProcess 沙盒内发现与解码未验证，VDBOX DW51 未签收，禁止提交实验媒体命令。")


def verify_graphics(folder):
    repo = tier1.HERE.parent/"native-kext"
    subprocess.run([sys.executable, "-B", "-Werror", "scripts/check_package.py",
                    KDK.parents[2], folder, "1"], cwd=repo, check=True, timeout=90)
    for item in PACKAGES["kext"]:
        bundle = folder/item
        command("codesign", "--verify", "--strict", bundle)
        exe = bundle/"Contents/MacOS"/bundle.stem
        diagnostic_keys(exe)
        require(command("lipo", "-archs", exe) == "x86_64", "wrong architecture "+item)


def inventory(root):
    ids, graph, info = {}, {}, {}
    for folder in ("Kexts", "Bundles"):
        for bundle in sorted((root/folder).iterdir()):
            data = plistlib.loads((bundle/"Contents/Info.plist").read_bytes())
            ident = data["CFBundleIdentifier"]
            require(ident not in ids, "duplicate BundleID "+ident)
            ids[ident] = bundle.name
            info[bundle.name] = data
            if folder == "Kexts":
                graph[ident] = [key for key in data["OSBundleLibraries"] if not key.startswith("com.apple.")]
    for item, data in info.items():
        require(data["CFBundleIdentifier"] == "org.hacktion."+Path(item).stem and
                data["CFBundleExecutable"] == Path(item).stem and
                data["CFBundlePackageType"] == ("KEXT" if item.endswith(".kext") else "BNDL"),
                "wrong identity "+item)
    require(all(dep in graph for deps in graph.values() for dep in deps), "missing dependency")
    return ids, [ids[key] for key in TopologicalSorter(graph).static_order()]


def render(plan):
    return f"""# ⚠️ {WARNING}

仅供独立测试 U 盘离线审查。先验收 Tier 2，备好原盘、救援盘、外接键鼠与测试盘完整备份。
包根执行 `shasum -a 256 -c SHA256SUMS`。同目录散列及临时签名不能证明来源或系统信任。

- ACPI/Add 启用 {", ".join(plan["acpi_enable"])}。停用已有的 {", ".join(plan["acpi_disable"])}。
  按 JSON firmware_required 复核固件重命名和类型。未验证则停止。
- Kernel/Add 停用 {", ".join(plan["kernel_disable"])} 及嵌套插件。隔离 EPP、背光与 GPIO 写入方。
  按 JSON kernel_enable 依次审查 {", ".join(plan["kernel_enable"])}。核实 XeFramebuffer 先附着。
  加载顺序不能保证服务启动顺序。用同版 ocvalidate 检查。不得降低安全策略。
- Bundles 仅供用户态离线审阅，不放入 Kernel/Add，不安装。未验证系统发现、权限或硬解。
- Evidence 下的两份导入表含 SystemKC 依赖，禁止按 BootKC-only 注入。Discovery 仅是离线证据。
- 检查 XeGraphicsDiag 和 XeFramebufferDiag 的启动或恢复状态、双 GT、IRQ、GOP 和 VBL。缺失不签收。
- 获单独授权后由机主手动选盘。开机运行 `python3 -B -Werror native-platform/acceptance/verify_tier3_live.py`。
  黑屏、输入异常、故障计数或卡死立即停止，关机拔实验盘，手动选原盘，离线恢复测试盘备份。
"""


def assemble(root):
    require(GRAPHICS.exists(), "缺少 "+str(GRAPHICS))
    media = locate("media")
    plan = tier2.prepare(root)
    (root/"Bundles").mkdir()
    (root/"Evidence").mkdir()
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        for group, source in (("kext", GRAPHICS), ("media", media)):
            digest = manifest(source, group)
            folder = Path(tmp)/group
            shutil.copytree(source, folder, symlinks=True)
            require(manifest(folder, group) == digest, "changed during copy "+group)
            if group == "kext":
                require((folder/"REVIEW.txt").read_text().splitlines()[:1] == [HEADER], "requires START=1")
                verify_graphics(folder)
            else:
                inspect(folder, group, set(), set())
            require(manifest(folder, group) == digest, "changed during verification "+group)
            plan[group+"_manifest_sha256"] = digest
            for file in (IMPORT_MAPS if group == "kext" else ("Discovery.md", "discovery.txt")):
                (folder/file).rename(root/"Evidence"/file)
            for item in PACKAGES[group]:
                if item.endswith(".kext"):
                    dest = root/"Kexts"
                    plan["kernel_enable"][item] = dict(BundlePath=item, Enabled=True, Arch="x86_64",
                        PlistPath="Contents/Info.plist", ExecutablePath="Contents/MacOS/"+Path(item).stem)
                else:
                    dest = root/"Bundles"
                (folder/item).rename(dest/item)
    ids, order = inventory(root)
    require(set(order) == set(plan["kernel_enable"]) and len(order) == 5 and len(ids) == 7,
            "incomplete inventory")
    plan.update(tier=3, unchanged=[], bundle_ids=ids, kernel_enable={k: plan["kernel_enable"][k] for k in order},
                graphics_start=1, signatures_verified=True, media_live_verified=False)
    plan["kernel_disable"] += ["VoodooGPIO.kext", "IntelXe.kext", "IntelXeFB.kext", "NMX*", "NVRM*"]
    tier1.finalize(root, dict(warning=WARNING, **plan), render(plan))


if __name__ == "__main__":
    try:
        tier1.publish(OUTPUT, assemble)
    except (ValueError, KeyError, OSError, ExpatError, plistlib.InvalidFileException, subprocess.SubprocessError) as exc:
        sys.exit(str(exc))
