#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline review only. No destination argument, mount, installation or loading.
set -euo pipefail
[[ $# == 0 ]] || exit 2
cd "$(dirname "$0")/.."
umask 077
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
dest=/tmp/native-input-usb-stage
[[ $(cd /tmp && pwd -P) == /private/tmp ]]
stage=$(mktemp -d /tmp/native-input-usb-stage.XXXXXXXX)
trap 'if [[ -f "$stage/REVIEW.txt" ]]; then cat "$stage/REVIEW.txt" >&2; fi' ERR
{
    echo 'OFFLINE ONLY | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=0 | FLMH_KBD_ALLOW_START=0'
    echo 'Stage 4g | Internal FLMHSet1Provider. PS2K matching and port I/O only in START=1. No EC bindings.
    Typing suppression tested on synthetic frames. No live input acceptance.
    PCI owner disabled. START=0 refuses start.
    INTC1083 GPI0 resource 0 / group 2 bit 9 / Level ActiveLow. PADBAR and ownership need live review.
    Touchpad HID ID 4 only. Keyboard ID 1 + Consumer ID 2. MT2 parser is host-only. No hardware acceptance. DO NOT INSTALL.'
    scripts/verify_input.sh
    for device in FLMHTouchpad FLMHKeyboard; do
        bundle=$device.kext
        bin=$bundle/Contents/MacOS/$device
        if cmp -s "build/start-0/$bin" "build/start-1/$bin"; then
            echo 'START binaries unexpectedly identical'
            exit 1
        fi
        mkdir -p "$stage/$bundle/Contents/MacOS"
        cp "build/start-0/$bin" "$stage/$bin"
        cp "build/start-0/$bundle/Contents/Info.plist" "$stage/$bundle/Contents/"
        plutil -lint "$stage/$bundle/Contents/Info.plist"
        codesign --force --sign - --timestamp=none "$stage/$bundle"
        codesign -v --strict --verbose=2 "$stage/$bundle"
        python3 -B abi/25G342/verify.py "$K" "$stage/$bin" 0
    done
    echo 'PASS signed START=0 copy | ad hoc | SHA256SUMS covers bundle and REVIEW.txt'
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
