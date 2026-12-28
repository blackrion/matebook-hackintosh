#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline preflight only. No device submission, installation or volume discovery.
set -euo pipefail
cd "$(dirname "$0")/../.."
umask 077
root=/tmp/native-media-usb-stage
mkdir -p "$root"
[[ -d $root && ! -L $root && -O $root ]]
stage=$(mktemp -d "$root/review.XXXXXXXX")
echo "Staging $stage"
native-media/scripts/build_stage2_avd.sh --offline | tee "$stage/build.log"
release=$(awk '/^Evidence / {print $2; exit}' "$stage/build.log")/release
abi=$PWD/native-media/abi/25G342
cd "$stage"
bundle=XeVADriver.bundle
ditto "$release/$bundle" "$bundle"
python3 -B "$abi/discovery.py" "$bundle" | tee discovery.txt
cp "$abi/Discovery.md" .
plist=$bundle/Contents/Info.plist
bin=$bundle/Contents/MacOS/XeVADriver
[[ ! -e $bin.dSYM ]]
plutil -lint "$plist"
[[ $(plutil -extract CFBundleExecutable raw "$plist") == XeVADriver ]]
[[ $(plutil -extract CFBundleIdentifier raw "$plist") == org.hacktion.XeVADriver ]]
[[ $(plutil -extract CFBundlePackageType raw "$plist") == BNDL ]]
codesign --verify --strict "$bundle"
codesign -dv "$bundle" 2>signature.txt
grep -Fx 'Signature=adhoc' signature.txt
nm -gjU "$bin" | LC_ALL=C sort >exports.txt
printf '%s\n' _AVD_CreateAVDAccelerator _AVD_DestroyAVDAccelerator | diff -u - exports.txt
otool -L "$bin" | tee deps.txt
diff -u <(tail -n +2 "$release/deps") <(tail -n +2 deps.txt)
nm -u "$bin" >imports.txt
if grep -Ei 'libav(codec|util|format)|ffmpeg|vulkan|libanv|Metal|_MTL|LLVM|GPUCompiler' deps.txt imports.txt; then
    exit 1
fi
"$release/host" "$stage/$bin" | tee offline.txt
grep -Fx "gpu_bundle_is_path_trusted=0 $stage/$bin" offline.txt
grep -Fx "offline concurrent 4x100 shared/private PASS" offline.txt
for route in "AVC ENC 84/84" "AVC PAK 84/84" "HEVC Encode Main 122/122" "HEVC Encode Main10 122/122"; do
    grep -Fx "offline AVD $route DWORD PASS" offline.txt
done
cat >REVIEW.txt <<'TXT'
XeVADriver.bundle · 8086:7D55 · Tahoe 25G342 · 仅供机主离线审阅
Phase C4 离线复核共享和独立会话 4×100 轮，构建日志含 ASan/UBSan、TSan 与 release。
跨进程 ID 查找仅用于合成图案。三队列在途采样和多帧 DPB 宿主不随 bundle 安装。
私有 GT1 实例参数不扩充 Apple 能力表。VCS0、VCS1、VECS0 真机仅允许 MI 标记测试。
此目录未安装到系统或写入 USB。签名为 ad-hoc。请在本目录执行 shasum -a 256 -c SHA256SUMS。
核对 exports.txt、deps.txt、signature.txt 和 offline.txt。信任函数在临时 Mach-O 路径返回 0，
不能据此推断系统自动发现、安装许可或硬件解码可用。仅隔离宿主支持私有 XE_REPLAY 协议。
AVP/VEBOX/HCP/MFX 与 AVC ENC/PAK、私有 HEVC Encode 均为离线片段，禁止提交。此脚本没有执行 --live。
TXT
find "$bundle" -type f | LC_ALL=C sort | while IFS= read -r file; do
    shasum -a 256 "$file"
done >SHA256SUMS
shasum -a 256 Discovery.md discovery.txt REVIEW.txt build.log signature.txt exports.txt deps.txt imports.txt offline.txt >>SHA256SUMS
shasum -a 256 -c SHA256SUMS
echo "Offline preflight PASS $stage"
