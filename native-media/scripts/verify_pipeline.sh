#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
out=$(mktemp -d /tmp/native-pipeline.XXXXXXXX)
echo "Pipeline evidence $out"
v=native-media/vdbox
for mode in sanitize thread release; do
    flags=(-O2)
    case $mode in
        sanitize) flags=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all) ;;
        thread) flags=(-O1 -fsanitize=thread) ;;
    esac
    native_queue native_binary "$native_cc" -std=c11 -arch x86_64 -Wall -Wextra -Werror -g \
        "${flags[@]}" "$v"/{test_pipeline,xe_lpm,hevc_hcp,av1_avp,vecs,encode_session,encode_pak}.c -o "$out/$mode"
done
native_wait
for mode in sanitize thread release; do
    "$out/$mode" >"$out/$mode.bin"
    grep -Fx "Tile4 pipeline 4x200 completed=784 flush=4 reset=4 corrupt=8 outstanding=0 PASS" "$out/$mode.bin"
done
native-media/scripts/audit_media.sh static "$out/" "$out/release"
leaks --atExit -- "$out/release" >"$out/leaks"
grep -a '0 leaks for 0 total leaked bytes' "$out/leaks"
