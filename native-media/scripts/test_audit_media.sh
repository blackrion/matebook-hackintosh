#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline Mach-O fixtures. Never execute a binary with a forbidden dependency.
set -euo pipefail
cd "$(dirname "$0")/../.."
audit=native-media/scripts/audit_media.sh
out=$(mktemp -d /tmp/media-audit.XXXXXXXX)
trap 'rm -rf "$out"' EXIT
expect_failure() {
    local expected=$1 status=0
    shift
    "$@" >"$out/log" 2>&1 || status=$?
    if [[ $status != "$expected" ]]; then
        cat "$out/log" >&2
        echo "Expected $expected, got $status" >&2
        exit 1
    fi
}

echo 'int main(void) { return 0; }' >"$out/main.c"
xcrun clang "$out/main.c" -framework IOKit -o "$out/control"
"$audit" static "$out/" "$out/control"
xcrun clang "$out/main.c" -framework Metal -o "$out/direct"
expect_failure 1 "$audit" static "$out/" "$out/direct"
grep -q 'Metal.framework' "$out/deps"
for symbol in MTLCreateSystemDefaultDevice vkCreateInstance avcodec_open2 anv_CreateDevice spvContextCreate; do
    echo "extern void $symbol(void); void probe(void) { $symbol(); }" |
        xcrun clang -x c - -bundle -undefined dynamic_lookup -o "$out/XeVADriver"
    expect_failure 1 "$audit" static "$out/" "$out/XeVADriver"
    grep -q "_$symbol" "$out/imports"
done

DYLD_PRINT_LIBRARIES=1 "$out/control" 2>"$out/control.dyld"
cp "$out/control.dyld" "$out/media.dyld"
"$audit" dyld "$out"
echo 'dyld[42]: <ABC> /tmp/path with spaces/libSPIRV.dylib' >>"$out/media.dyld"
expect_failure 2 "$audit" dyld "$out"
grep -Fx '/tmp/path with spaces/libSPIRV.dylib' "$out/additional.hits"
: >"$out/media.dyld"
expect_failure 1 "$audit" dyld "$out"
echo "PASS direct link, imports, shared/extra images and missing trace"
