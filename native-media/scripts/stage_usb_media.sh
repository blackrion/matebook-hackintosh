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
native-media/scripts/verify_pipeline.sh 2>&1 | tee "$stage/pipeline.txt"
native-media/scripts/verify_vecs.sh | tee "$stage/vecs.txt"
vecs=$(awk '/^VECS evidence / {print $3; exit}' "$stage/vecs.txt")
cp "$vecs/release.bin" "$stage/vecs.bin"
native-media/scripts/verify_encode_session.sh 2>&1 | tee "$stage/encode.txt"
encode=$(awk '/^Encode evidence / {print $3; exit}' "$stage/encode.txt")
cp "$encode/release.bin" "$stage/encode.bin"
release=$(awk '/^Evidence / {print $2; exit}' "$stage/build.log")/release
abi=$PWD/native-media/abi/25G342
repo=$PWD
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
"$repo/native-media/scripts/audit_media.sh" static ./ "$bin"
mv deps deps.txt
mv imports imports.txt
rm audit
diff -u <(tail -n +2 "$release/deps") <(tail -n +2 deps.txt)
# B6 builds its probe at a relative path. Keep that output outside the checkout.
probe=$(mktemp -d /tmp/va-contract.XXXXXXXX)
mkdir -p "$probe/kext/build"
ln -s "$repo/native-kext/tests" "$probe/kext/tests"
ln -s "$repo/native-media" "$probe/native-media"
digest=$(shasum -a 256 "$bin" | awk '{print $1}')
(cd "$probe/kext" && XE_ENABLE_VA=1 XE_VA_BUNDLE="$stage/$bundle" XE_VA_APPROVED_SHA256="$digest" \
    python3 -B "$repo/native-kext/scripts/va_contract.py") >contract.txt
grep -Fx 1 contract.txt
echo "$digest  $bin" >>contract.txt
"$release/factory" "$stage/$bin" | tee factory.txt
grep -Fx "gpu_bundle_is_path_trusted=0 $stage/$bin" factory.txt
grep -Fx "25G342 ordinary factory 8x200 + contested destroy PASS" factory.txt
grep -Fx "Xe_LPM+ 12 routes + invalid requests + IDR/seek PASS" factory.txt
for fps in 24 30 60 120; do
    grep -Fx "B-pyramid $fps fps 10000/10000 reordered errors=0 drops=0 PASS" factory.txt
done
cp "$release/offline" offline.txt
grep -Fx "offline concurrent 8x200 shared/private AVC Main Main10 AV1 VEBOX PASS" offline.txt
for route in "AVC ENC 84/84" "AVC PAK 84/84" "HEVC Encode Main 122/122" "HEVC Encode Main10 122/122"; do
    grep -Fx "offline AVD $route DWORD PASS" offline.txt
done
cat >REVIEW.txt <<'TXT'
XeVADriver.bundle · 8086:7D55 · Tahoe 25G342 · 仅供机主离线审阅
Phase C8 普通发现、能力查询和重排 8×200 轮，独立回放 8×200 轮，构建日志含 ASan/UBSan、TSan 与 release。
factory.txt 验证 12 项私有声明及四档各 10000 帧的时间戳顺序，未测实时吞吐。
跨进程 ID 查找仅用于合成图案。三队列在途采样和多帧 DPB 宿主不随 bundle 安装。
私有 GT1 实例参数不扩充 Apple 能力表。VCS0、VCS1、VECS0 真机仅允许 MI 标记测试。
encode.bin 为 AVC/Main/Main10 各 IDR、P 一组，共 1511 DWORD，仅离线验证，VCS0 编码首帧未签收。
pipeline.txt 记录四路并发合成地址回放、取消与错包恢复。仅验证命令和引用，不验证像素或硬件。
vecs.txt 另记录 1080p、2880×1920、4K60 解码表面与缩放预算模拟，未提交 VCS0/VECS0。
vecs.bin 为四组离线 CSC 样本，禁止提交。DW51 bit 0 仍为 Level A。
此目录未安装到系统或写入 USB。签名为 ad-hoc。请在本目录执行 shasum -a 256 -c SHA256SUMS。
核对 exports.txt、deps.txt、signature.txt 和 offline.txt。信任函数在临时 Mach-O 路径返回 0，
不能据此推断系统自动发现、安装许可或硬件解码可用。普通工厂仅发现，未发布编解码能力。
factory.txt 来自本包，offline.txt 来自未打包的独立回放测试。contract.txt 自算摘要只验证 B6 接口，不代表部署批准。
AVP/VEBOX/HCP/MFX 与 AVC ENC/PAK、私有 HEVC Encode 均为离线片段，禁止提交。此脚本没有执行 --live。
TXT
find "$bundle" -type f | LC_ALL=C sort | while IFS= read -r file; do
    shasum -a 256 "$file"
done >SHA256SUMS
shasum -a 256 pipeline.txt encode.txt encode.bin vecs.txt vecs.bin Discovery.md discovery.txt REVIEW.txt build.log signature.txt exports.txt deps.txt imports.txt offline.txt factory.txt contract.txt >>SHA256SUMS
shasum -a 256 -c SHA256SUMS
echo "Offline preflight PASS $stage"
