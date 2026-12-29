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
"$abi/../../scripts/audit_media.sh" static ./ "$bin"
mv deps deps.txt
mv imports imports.txt
rm audit
diff -u <(tail -n +2 "$release/deps") <(tail -n +2 deps.txt)
"$release/factory" "$stage/$bin" | tee factory.txt
find "$bundle" -type f | LC_ALL=C sort | while IFS= read -r file; do
    shasum -a 256 "$file"
done >SHA256SUMS
shasum -a 256 pipeline.txt encode.txt encode.bin vecs.txt vecs.bin Discovery.md discovery.txt build.log signature.txt exports.txt deps.txt imports.txt factory.txt >>SHA256SUMS
shasum -a 256 -c SHA256SUMS
echo "Offline preflight PASS $stage"
