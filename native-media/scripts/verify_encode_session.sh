#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
out=$(mktemp -d /tmp/native-encode.XXXXXXXX)
echo "Encode evidence $out"
v=native-media/vdbox
for mode in sanitize thread release; do
    flags=(-O2)
    case $mode in
        sanitize) flags=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all) ;;
        thread) flags=(-O1 -fsanitize=thread) ;;
    esac
    native_queue native_binary "$native_cc" -std=c11 -arch x86_64 -Wall -Wextra -Werror -g \
        "${flags[@]}" "$v"/{test_encode_session,encode_session,encode_pak}.c -o "$out/$mode"
done
native_wait
for mode in sanitize thread release; do
    "$out/$mode" >"$out/$mode.bin"
    # Six pictures from intel_encode.cpp session, including reserved DWORDs.
    echo "3679e6968c3db127db026a302bc2672e6338bf673e80277be8cd941755cd3d10  $out/$mode.bin" | shasum -a 256 -c -
done
native-media/scripts/audit_media.sh static "$out/" "$out/release"
leaks --atExit -- "$out/release" >"$out/leaks"
grep -a '0 leaks for 0 total leaked bytes' "$out/leaks"
