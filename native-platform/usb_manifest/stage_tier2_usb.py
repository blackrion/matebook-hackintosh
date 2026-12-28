#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Assemble the isolated Tier 2 delta without accessing boot volumes."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from usb_manifest import stage_tier1_usb as tier1
from usb_manifest.verify_stack_bundle import KDK, command, manifest, require

SOURCE = Path("/tmp/native-platform-usb-stage-isolated")
OUTPUT = Path("/tmp/native-tier2-usb-stage")
BUNDLE = "FLMHPlatformNative.kext"
HEADER = "OFFLINE ONLY | 25G342 x86_64 | FLMH_NATIVE_ALLOW_START=1"


def copy_platform(source, target):
    if not source.exists():
        raise ValueError("缺少隔离平台包，请执行 FLMH_STAGE_ALLOW_START=1 native-platform/flmh-trim/build.sh")
    expected = manifest(source, "platform")
    shutil.copytree(source, target, symlinks=True)
    require(manifest(target, "platform") == expected, "platform changed while copying")
    require((target/"REVIEW.txt").read_text().splitlines()[:1] == [HEADER], "requires isolated START=1")
    return expected


def verify_platform(folder):
    bundle = folder/BUNDLE
    command("codesign", "--verify", "--strict", bundle)
    src = tier1.HERE/"flmh-trim"
    expected = plistlib.loads((src/"Info.plist").read_bytes())
    expected["OSBundleLibraries"].update({"com.apple.iokit.IOACPIFamily": "1.4",
                                          "com.apple.kpi.unsupported": "25.6.0"})
    require(plistlib.loads((bundle/"Contents/Info.plist").read_bytes()) == expected, "platform plist mismatch")
    exe = bundle/"Contents/MacOS/FLMHPlatformNative"
    log = subprocess.check_output([sys.executable, "-B", "-Werror", src/"verify.py", exe, "1"],
                                  env=dict(os.environ, FLMH_OFFLINE_KDK=str(KDK.parents[2])),
                                  text=True, timeout=60)
    return dict(start=1, signature_verified=True, sha256=tier1.digest(exe), abi=log.splitlines())


def render(plan):
    return f"""# Tier 2 独立测试 U 盘审查单

未验证启动。只在 Tier 1 同四表、双输入已验收后单独替换平台。备好外接键鼠、原盘或救援盘、
测试盘完整备份。包根执行 `shasum -a 256 -c SHA256SUMS`。仅审查测试盘 OC 增量。

- ACPI/Add 启用 {", ".join(plan["acpi_enable"])}。停用已存在的 {", ".join(plan["acpi_disable"])}。
  保持 Patch 并核对 JSON firmware_required，固件未核验则停止。
- Kernel/Add 保持 {", ".join(tier1.DISABLE)} 及其插件停用。保留 IntelXe、IntelXeFB 及依赖。
  把现役 FLMHPlatform.kext（com.flmh.FLMHPlatform）的 Enabled 设为 false。核对 EC、SMC 消费者，
  确保旧 HWP EPP 和背光写入方已隔离，否则停止。按 JSON kernel_enable 启用双输入和
  FLMHPlatformNative.kext，禁止两套平台并存。用同版 ocvalidate 验证。机主手动选盘。

## 开机只读复核

```sh
kmutil showloaded | grep -E 'FLMH|Voodoo|IntelXe'
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py
ioreg -r -c FLMHPlatformNative -lw0 | grep -E 'BatteryDeciKelvin|PackageThermalDelta|Fan[01]RPM|KeyboardBacklightLevel|BacklightRestoreFailed|AppliedEPP|PolicyValid|RestorePending'
```

确认只加载新平台。冷启、插拔电源、唤醒后分别重复采样。四表排除 BTMP，BatteryDeciKelvin
预期无效（4294967295），不能折算温度。PackageThermalDelta 是温差。双风扇分别记录 RPM，
0 可为停转，4294967295 无效。逐档人工观察背光 0/1/2 与刷新后的读数，BacklightRestoreFailed
应为否。命令只读快照，未能切档或刷新则记未验证。PolicyValid 应为真、RestorePending 为否，
AppliedEPP 交流 48、电池 128，256 无效。属性不能独立证明每核寄存器或物理亮度。

## 一分钟回滚操作

异常立即停止，关机后拔测试盘，手动选原盘或救援盘。回到桌面复查加载列表，
应恢复旧 FLMHPlatform 且无 FLMHPlatformNative。离线恢复测试盘完整备份并复验。
一分钟指发起回滚，不保证开机耗时。不动内置盘、NVRAM 或安全策略。
"""


def prepare(root):
    plan = tier1.prepare(root)
    with tempfile.TemporaryDirectory(dir=root) as work:
        folder = Path(work)/"platform"
        expected = copy_platform(SOURCE, folder)
        evidence = verify_platform(folder)
        require(manifest(folder, "platform") == expected, "platform changed during verification")
        (folder/BUNDLE).rename(root/"Kexts"/BUNDLE)
    plan.update(tier=2, platform_manifest_sha256=expected, platform_checks={BUNDLE: evidence},
                kernel_disable=tier1.DISABLE + ["FLMHPlatform.kext"], unchanged=["IntelXe", "IntelXeFB"])
    plan["kernel_enable"][BUNDLE] = dict(BundlePath=BUNDLE, Enabled=True, Arch="x86_64",
                                         PlistPath="Contents/Info.plist", ExecutablePath="Contents/MacOS/FLMHPlatformNative")
    return plan


def assemble(root):
    plan = prepare(root)
    tier1.finalize(root, plan, render(plan))


if __name__ == "__main__":
    try:
        tier1.publish(OUTPUT, assemble)
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(str(exc))
