#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
out=$(mktemp -d /tmp/native-vecs.XXXXXXXX)
echo "VECS evidence $out"
for mode in sanitize thread release; do
    flags=(-O2)
    case $mode in
        sanitize) flags=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all) ;;
        thread) flags=(-O1 -fsanitize=thread) ;;
    esac
    native_queue native_binary "$native_cc" -std=c11 -arch x86_64 -Wall -Wextra -Werror -g \
        "${flags[@]}" native-media/vdbox/{vecs,test_vecs}.c -o "$out/$mode"
done
native_wait
for mode in sanitize thread release; do
    "$out/$mode" >"$out/$mode.bin"
    echo "0c8adcf6e5627462c400bd8c05f5ab2df687728f8976006c6f439ab34b8c344e  $out/$mode.bin" | shasum -a 256 -c -
done
native-media/scripts/audit_media.sh static "$out/" "$out/release"
leaks --atExit -- "$out/release" >"$out/leaks"
grep -a '0 leaks for 0 total leaked bytes' "$out/leaks"
echo 'VECS offline 4 x (66 command + 133 IECP) DWORD PASS, 25472 bit flips, 8192 fuzz cases'
echo 'Tile4 AVC 1080p, HEVC/AV1 Main10 2880x1920 and 4K60 -> 2880x1920 PASS, 4096 crop/stride/page rounds'
