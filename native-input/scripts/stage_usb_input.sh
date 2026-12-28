#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline review only. No destination argument, mount, installation or loading.
set -euo pipefail
[[ $# == 0 ]] || exit 2
cd "$(dirname "$0")/.."
export PATH="$PATH:$HOME/.local/bin"
umask 077
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
start=${FLMH_STAGE_ALLOW_START-0}
case "$start" in
    0) dest=/tmp/native-input-usb-stage ;;
    1) dest=/tmp/native-input-usb-stage-isolated ;;
    *) echo 'FLMH_STAGE_ALLOW_START must be 0 or 1' >&2; exit 2 ;;
esac
[[ $(cd /tmp && pwd -P) == /private/tmp ]]
stage=$(mktemp -d "$dest.XXXXXXXX")
trap 'if [[ -f "$stage/REVIEW.txt" ]]; then cat "$stage/REVIEW.txt" >&2; fi' ERR
{
    if [[ $start == 0 ]]; then
        echo 'OFFLINE ONLY | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=0 | FLMH_KBD_ALLOW_START=0'
        echo 'Both owners refuse start. No port access. DO NOT INSTALL.'
    else
        cat <<'REVIEW'
ISOLATED USB EXPERIMENT | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=1 | FLMH_KBD_ALLOW_START=1
仅限机主在 MateBook 14 2024 FLMH-XX-PCB 的独立测试 U 盘手动验证。未上机，签名为 ad hoc。
1. 保留可启动的原盘、已验证的救援盘和 U 盘完整备份。接好外置 USB 键鼠，确认可选启动盘。
   不改内置 EFI、Windows EFI、NVRAM 或系统安全策略。不与默认 START=0 包混装。
   在本目录执行 shasum -a 256 -c SHA256SUMS 并核对下方签名、KDK 和 START 记录。
2. 只在测试 U 盘的 OC/Kernel/Add 清单按 BundlePath 逐项核查，含嵌套 Plugins 和重复副本。
   触控板单测停用 VoodooI2C.kext、VoodooI2CHID.kext、其他 VoodooI2C* 卫星、
   VoodooGPIO.kext、VoodooI2CServices.kext 及对应 VoodooInput.kext，确保 INTC1083 无竞争。
   键盘单测停用 VoodooPS2Controller.kext、VoodooPS2Keyboard.kext、VoodooPS2Mouse.kext、
   VoodooPS2Trackpad.kext 及其余 VoodooPS2*。保留另一组现役驱动时须保留其必需依赖。
   联测停用以上两组和所有独立或内嵌 VoodooInput，若仍有依赖或资源冲突则停止。
3. 仅复制本轮目标到测试盘 EFI/OC/Kexts，Kernel/Add 的 Enabled 设为真，Arch=x86_64，
   BundlePath 为 FLMHTouchpad.kext 或 FLMHKeyboard.kext，PlistPath 为 Contents/Info.plist，
   ExecutablePath 为 Contents/MacOS/ 下同名无后缀文件。用对应版本 ocvalidate 检查配置。
   先各自单测，再联测。每次由机主手动选择测试盘，保存启动日志和只读 ioreg 快照。
4. ioreg -r -n FLMHLpss -lw0 检查 8086:7e78 所有者、FLMHTouchpad、IOHIDInterface
   (I2C, 1452:641, 1/2) → AppleMultitouchTrackpadHIDEventDriver → AppleMultitouchDevice。
   核实 Multitouch ID、尺寸、点击和握手。检查单指方向、边缘、机械拖拽、双指滚动缩放、
   三至五指手势和掌压。留意 GPIO 73 风暴、卡顿、丢触和异常唤醒。
   ioreg -r -n FLMHSet1Provider -lw0 检查 PS2K / PNP0303、FLMHKeyboard、HID；
   核对修饰键、方向键、Caps LED、音量和松键。专用 EC Fn 码未验证。松键后执行
   等待约 1 秒，执行 ioreg -r -c FLMHKeyboard -lw0 | grep -E 'FLMHUnknownScans|FLMHKeyboardStats'。
   按键前后比对 last_e0 和未知环。E077/E0F7 归属待查，清零帧也计数，须另核对系统实际动作。
   联测持续双指，打字后 250 ms 内新增触点应受抑制，窗口后恢复。按住键和触点睡醒，
   检查无粘键、残留点击、失联或重复服务。解析通过不能证明系统手势或 PM 成功。
5. 失去输入、卡死、panic 或任何异常即停止。关机拔掉实验盘，选择原盘或救援盘。
   离线还原测试 U 盘完整备份，核查原 Kernel/Add 与依赖、移除实验副本并复验 ocvalidate。
   保留失败日志，不在运行中卸载驱动，不自动重启。
REVIEW
    fi
    scripts/verify_input.sh
    for device in FLMHTouchpad FLMHKeyboard; do
        bundle=$device.kext
        bin=$bundle/Contents/MacOS/$device
        if cmp -s "build/start-0/$bin" "build/start-1/$bin"; then
            echo 'START binaries unexpectedly identical'
            exit 1
        fi
        mkdir -p "$stage/$bundle/Contents/MacOS"
        cp "build/start-$start/$bin" "$stage/$bin"
        cp "build/start-$start/$bundle/Contents/Info.plist" "$stage/$bundle/Contents/"
        plutil -lint "$stage/$bundle/Contents/Info.plist"
        codesign --force --sign - --timestamp=none "$stage/$bundle"
        codesign -v --strict --verbose=2 "$stage/$bundle"
        python3 -B abi/25G342/verify.py "$K" "$stage/$bin" "$start"
    done
    echo "PASS signed START=$start copy | ad hoc | SHA256SUMS covers bundles and REVIEW.txt"
} >"$stage/REVIEW.txt" 2>&1
trap - ERR
cat "$stage/REVIEW.txt"
(
    cd "$stage"
    find FLMHTouchpad.kext FLMHKeyboard.kext -type f | LC_ALL=C sort | while IFS= read -r file; do
        shasum -a 256 "$file"
    done >SHA256SUMS
    shasum -a 256 REVIEW.txt >>SHA256SUMS
    shasum -a 256 -c SHA256SUMS
)
# Atomic exchange on macOS. Refuse unrelated paths and keep the prior review.
python3 - "$stage" "$dest" <<'PY'
import ctypes
import os
import stat
import sys
src, dst = sys.argv[1:]
if not os.path.lexists(dst):
    os.rename(src, dst)
else:
    st = os.lstat(dst)
    if (not stat.S_ISDIR(st.st_mode) or st.st_uid != os.getuid()
            or st.st_dev != os.stat(src).st_dev or st.st_mode & 0o077
            or set(os.listdir(dst)) not in (
                {'FLMHTouchpad.kext', 'REVIEW.txt', 'SHA256SUMS'},
                {'FLMHTouchpad.kext', 'FLMHKeyboard.kext', 'REVIEW.txt', 'SHA256SUMS'})):
        sys.exit('refusing to replace unrelated staging path')
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.renamex_np(os.fsencode(src), os.fsencode(dst), 2):  # RENAME_SWAP
        raise OSError(ctypes.get_errno(), 'renamex_np')
    print('Previous review preserved at', src)
PY
echo "Review ready at $dest"
