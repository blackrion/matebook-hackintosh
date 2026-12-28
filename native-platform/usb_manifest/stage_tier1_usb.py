#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build only a Tier 1 review tree. Never discover volumes or edit OpenCore."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
from acpi.verify_minimal_set import ACPI, REQUIRED, ROLLBACK, audit
from usb_manifest.verify_stack_bundle import KDK, diagnostic_keys, PACKAGES, command, directory, manifest, require

INPUT = Path("/tmp/native-input-usb-stage-isolated")
OUTPUT = Path("/tmp/native-tier1-usb-stage")
HEADER = "ISOLATED USB EXPERIMENT | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=1 | FLMH_KBD_ALLOW_START=1"
HINT = "缺少隔离输入包，请先执行 FLMH_STAGE_ALLOW_START=1 native-input/scripts/stage_usb_input.sh"
DISABLE = ["VoodooI2C*", "VoodooInput", "VoodooPS2*"]
KEEP = ["IntelXe", "IntelXeFB", "FLMHPlatform"]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def copy_inputs(source, target):
    if not source.exists():
        raise ValueError(HINT)
    expected = manifest(source, "input")
    shutil.copytree(source, target, symlinks=True)
    require(manifest(target, "input") == expected, "input changed while copying")
    require((target/"REVIEW.txt").read_text().splitlines()[:1] == [HEADER], "requires isolated START=1")
    return expected


def verify_inputs(root):
    version = plistlib.loads((KDK.parent/"CoreServices/SystemVersion.plist").read_bytes())
    require(version["ProductBuildVersion"] == "25G342" and command("sw_vers", "-buildVersion") == "25G342"
            and command("uname", "-m") == "x86_64", "requires 25G342 KDK and x86_64 host")
    verifier = HERE.parent/"native-input/abi/25G342/verify.py"
    evidence = {}
    for item in PACKAGES["input"]:
        bundle = root/item
        exe = bundle/"Contents/MacOS"/bundle.stem
        command("codesign", "--verify", "--strict", bundle)
        info = plistlib.loads((bundle/"Contents/Info.plist").read_bytes())
        require(info["CFBundleIdentifier"] == "org.hacktion."+bundle.stem and
                info["CFBundleExecutable"] == bundle.stem and info["CFBundlePackageType"] == "KEXT",
                "wrong bundle "+item)
        if bundle.stem == "FLMHTouchpad":
            require(info["IOKitPersonalities"] == {"FLMHLpss": dict(IOClass="FLMHLpss",
                    CFBundleIdentifier=info["CFBundleIdentifier"], IOProviderClass="IOPCIDevice",
                    IOPCIPrimaryMatch="0x7e788086")}, "unexpected LPSS owner")
        with tempfile.TemporaryDirectory() as work:
            (Path(work)/"build").mkdir()
            log = subprocess.check_output([sys.executable, "-B", "-Werror", verifier, KDK.parent, exe, "1"],
                                          cwd=work, text=True, timeout=60)
        evidence[item] = dict(start=1, signature_verified=True, sha256=digest(exe), diagnostic_keys=diagnostic_keys(exe), abi=log.splitlines())
    return evidence


def verify_aml(folder, hashes):
    require(set(hashes) == {"SSDT-"+n+".aml" for n in REQUIRED} ==
            {p.name for p in folder.iterdir()}, "missing or extra AML")
    for name, expected in hashes.items():
        path = folder/name
        require(path.is_file() and not path.is_symlink() and digest(path) == expected, "AML SHA256 "+name)
        data = path.read_bytes()
        require(len(data) >= 36 and data[:4] == b"SSDT" and int.from_bytes(data[4:8], "little") == len(data)
                and sum(data) % 256 == 0, "invalid ACPI header/checksum "+name)


def compile_tables(folder):
    result = audit()
    require(result["valid"], "iasl / SSDT audit failed: "+str(result["errors"]))
    folder.mkdir()
    hashes = {}
    for name, row in result["kept"].items():
        filename = "SSDT-"+name+".aml"
        command("iasl", "-p", folder/filename, ACPI/row["path"])
        hashes[filename] = row["iasl"]["sha256"]
    verify_aml(folder, hashes)
    return hashes, result["firmware_required"]


def render(plan):
    return f"""# Tier 1 独立测试 U 盘审查单

仅供机主离线审查，未验证启动。保留原盘、救援盘、测试盘完整备份，接好外置 USB 键鼠。
在包根运行 `shasum -a 256 -c SHA256SUMS`。只复制 ACPI 和 Kexts 内文件到测试盘对应 OC 子目录。
先在相同四表、原输入栈下取得可启动基线，再仅替换输入组。若同时删表换驱动，无法单独归因。

- ACPI/Add 按 Path 启用或覆盖同名条目，避免重复：{", ".join(plan["acpi_enable"])}。
- 仅停用已存在的 C 类候选：{", ".join(plan["acpi_disable"])}。BTMP 缺失时不承诺电池温度。
- 保持原 ACPI/Patch，逐项核对 JSON firmware_required 中的重命名与类型。未验证 DSDT 时停止。
- Kernel/Add 仅停用 {", ".join(DISABLE)}，含独立和内嵌插件。检查残留依赖、VoodooGPIO 与
  INTC1083、LPSS、PS2K 所有权。若有竞争则停止，不扩大修改范围。
- 启用 {", ".join(plan["kernel_enable"])}。逐项使用 JSON kernel_enable 的字段，保持其余顺序。
- 保持 {", ".join(KEEP)} 及其依赖不动，不引入 FLMHPlatformNative。用同版 ocvalidate 验证。
  不改内置盘、NVRAM 或安全策略。由机主手动选盘。

## 实机验收

- [ ] 亮屏与外接输入正常。用 `kmutil showloaded | grep -E 'FLMH|IntelXe|Voodoo'` 排查双驱。
- [ ] `ioreg -r -n FLMHLpss -lw0` 核对 FLMHTouchpad、IOHIDInterface、AppleMultitouchTrackpadHIDEventDriver、AppleMultitouchDevice。
- [ ] 单指方向、边缘、点击拖拽、双指滚动缩放、三至五指手势与掌压正常。
- [ ] `ioreg -r -n FLMHSet1Provider -lw0` 核对 PS2K/PNP0303、FLMHKeyboard、HID。测试修饰键、方向、Caps LED、按下与松开。
- [ ] FLMHLpss 的 FLMHDiag 已 streaming，FLMHTouchpad 的 FLMHStats 含打字抑制与超时释放统计，无解码和投递失败。
- [ ] 在仓库根执行 `python3 -B -Werror native-platform/acceptance/verify_tier1_live.py`。
  逐个按下并松开未映射 Fn 组合后重跑，回传 FLMHUnknownScans 和按键顺序。仅保留最近 32 条，独立 EC 事件不会入环。
- [ ] 持续双指时打字，250 ms 内抑制新增触点，窗口后恢复。确认无误点、拖拽中断。
- [ ] 按住键与触点睡醒，复查服务、松键、点击和手势，无粘键、重复枚举或丢失。
- [ ] 有异常立即停止，关机拔实验盘，选原盘或救援盘，保存日志，离线恢复测试盘完整备份并复验。
"""


def prepare(root):
    kexts = root/"Kexts"
    source_hash = copy_inputs(INPUT, kexts)
    evidence = verify_inputs(kexts)
    require(manifest(kexts, "input") == source_hash, "input changed during verification")
    for name in ("REVIEW.txt", "SHA256SUMS"):
        (kexts/name).unlink()
    hashes, firmware = compile_tables(root/"ACPI")
    entries = {item: dict(BundlePath=item, Enabled=True, Arch="x86_64", PlistPath="Contents/Info.plist",
                          ExecutablePath="Contents/MacOS/"+Path(item).stem) for item in evidence}
    plan = dict(tier=1, live_boot_verified=False, kdk="25G342", input_manifest_sha256=source_hash,
                input_checks=evidence, acpi_enable=hashes, firmware_required=firmware, firmware_verified=False,
                acpi_disable=["SSDT-"+n+".aml" for n in ROLLBACK], kernel_disable=DISABLE,
                kernel_enable=entries, unchanged=KEEP)
    return plan


def finalize(root, plan, instructions):
    prefix = f'TIER{plan["tier"]}'
    (root/(prefix+"_MANIFEST.json")).write_text(json.dumps(plan, indent=2, ensure_ascii=False)+"\n")
    (root/(prefix+"_OPENCORE_CHANGES.md")).write_text(instructions)
    lines = [digest(p)+"  "+str(p.relative_to(root)) for p in sorted(root.rglob("*")) if p.is_file()]
    (root/"SHA256SUMS").write_text("\n".join(lines)+"\n")
    subprocess.run(["shasum", "-a", "256", "-c", "SHA256SUMS"], cwd=root, check=True)


def assemble(root):
    plan = prepare(root)
    finalize(root, plan, render(plan))


def publish(output, build):
    require(len(sys.argv) == 1, "no destination arguments allowed")
    os.umask(0o077)
    with tempfile.TemporaryDirectory(dir="/tmp") as work:
        stage = Path(work)/"stage"
        stage.mkdir()
        build(stage)
        backup = None
        if output.exists() or output.is_symlink():
            directory(output)
            backup = Path(tempfile.mkdtemp(dir="/tmp", prefix=output.name+".previous."))/"stage"
            output.rename(backup)
        try:
            stage.rename(output)
        except OSError:
            if backup:
                backup.rename(output)
            raise
    print(output)


if __name__ == "__main__":
    try:
        publish(OUTPUT, assemble)
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(str(exc))
