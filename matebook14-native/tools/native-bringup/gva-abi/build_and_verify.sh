#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
root=/tmp/gva-abi-build
mkdir -p "$root"
build=$(mktemp -d "$root/run.XXXXXXXX")
name=IntelXeVADriverStub
contents="$build/$name.bundle/Contents"
mkdir -p "$contents/MacOS"
binary="$contents/MacOS/$name"
cat > "$contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>$name</string>
<key>CFBundleIdentifier</key><string>local.hacktion.$name</string>
<key>CFBundlePackageType</key><string>BNDL</string>
<key>CFBundleVersion</key><string>1</string>
</dict></plist>
PLIST
plutil -lint "$contents/Info.plist"
flags=(-arch x86_64 -std=c11 -Wall -Wextra -Werror)
xcrun clang "${flags[@]}" -bundle stub.c -o "$binary"
xcrun clang "${flags[@]}" verify.c -o "$build/verify"
otool -L "$binary" | tee "$build/dependencies"
awk 'NR > 1 && $1 != "/usr/lib/libSystem.B.dylib" {exit 1} END {if (NR != 2) exit 1}' "$build/dependencies"
exports=$(nm -gjU "$binary" | LC_ALL=C sort)
[[ "$exports" == $'_AVD_CreateAVDAccelerator\n_AVD_DestroyAVDAccelerator' ]]
"$build/verify" "$binary"
echo "PASS offline AVD stub"
