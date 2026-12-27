#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
out=/tmp/native-metal-proto
rev=f01e9b07a91f7e7ab730edfbb383b083f146067b
patch=native-metal/patches/mesa-f01e9b0.diff
cache=$HOME/.cache/hacktion-mesa-anv
if [[ -x "$cache/venv/bin/meson" ]]; then
    export PATH="$cache/venv/bin:$PATH"
fi
mkdir -p "$out"
base="$out/mesa-$rev-$(shasum -a 256 "$patch" | cut -c1-12)"
s="$base/src"
b="$base/build-release"
build_type=release
if [[ ${NM_VALIDATE:-0} == 1 ]]; then
    b="$base/build-validate"
    build_type=debugoptimized
    out="$out/skylight"
    mkdir -p "$out"
fi
if [[ ! -d "$s" ]]; then
    repo=${MESA_REPO:-$cache/mesa.git}
    if [[ -z ${MESA_REPO:-} ]] && ! git -C "$repo" cat-file -e "$rev^{commit}" 2>/dev/null; then
        repo="$out/upstream"
        git init -q "$repo"
        git -C "$repo" fetch --depth=1 https://gitlab.freedesktop.org/mesa/mesa.git "$rev"
    fi
    mkdir -p "$base"
    tmp=$(mktemp -d "$base/source.XXXXXX")
    git -C "$repo" archive "$rev" | tar -x -C "$tmp"
    git -C "$tmp" apply "$PWD/$patch"
    mv "$tmp" "$s"
fi
if [[ ! -f "$b/build.ninja" ]]; then
    # Mesa uses C99 array designators in its C++ tables. Keep our C flags strict.
    meson setup "$b" "$s" -Dcpp_args=-Wno-c99-designator --buildtype="$build_type" -Dplatforms= -Dvulkan-drivers= \
        -Dgallium-drivers= -Dvulkan-layers= -Dtools= -Dintel-elk=false \
        -Dintel-rt=disabled -Dllvm=disabled -Dglx=disabled -Degl=disabled \
        -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dshared-glapi=disabled \
        -Dperfetto=false -Dbuild-tests=false -Dxmlconfig=disabled -Dexpat=disabled \
        -Dspirv-tools=disabled -Dzstd=disabled -Dzlib=enabled
fi
# ISL dispatch tables reference all hardware variants in this Mesa revision.
targets=(
    src/intel/compiler/{brw/libintel_compiler,gen/libintel_compiler_gen,libintel_compiler_nir}.a
    src/compiler/{nir/libnir,libcompiler}.a
    src/intel/{common/libintel_common,dev/libintel_dev,mda/libmda}.a
    src/intel/isl/{libisl,libisl_tiled_memcpy,libisl_tiled_memcpy_sse41}.a
    src/intel/isl/libisl_per_hw_ver{40,50,60,70,75,80,90,110,120,125,200,300,350}.a
    src/util/{libxmlconfig,libmesa_util,blake3/libblake3}.a
    src/c11/impl/libmesa_util_c11.a
)
ninja -C "$b" -j "${JOBS:-6}" src/intel/genxml/gen125_pack.h "${targets[@]}"
libs=()
for target in "${targets[@]}"; do libs+=("$b/$target"); done
libs+=(-lc++ -lz)

# Match Mesa preprocessor ABI, including NDEBUG and HAVE_*.
python3 - "$b" > "$out/defines.rsp" <<'PY'
import json, shlex, sys
db = json.load(open(sys.argv[1] + '/compile_commands.json'))
cmd = next(e['command'] for e in db if e['file'].endswith('/nir_builder.c'))
print(shlex.join([a for a in shlex.split(cmd) if a.startswith('-D')]))
PY
flags=(-std=c11 -O2 -Wall -Wextra -Werror)
includes=("@$out/defines.rsp" -isystem "$s/include" -isystem intelxe-mtl/kernel/IntelXe/uapi)
for dir in src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml; do
    includes+=(-isystem "$b/$dir" -isystem "$s/$dir")
done
for name in metallib air_bc; do
    clang "${flags[@]}" -c native-metal/air/$name.c -o "$out/$name.o"
done
objs=("$out/metallib.o" "$out/air_bc.o")

audit_stage1() {
    local exe=$1 prefix=$2
    otool -L "$exe" | tee "$out/${prefix}dependencies.txt"
    if grep -Ei 'vulkan|libLLVM|nvmtl|spirv|libanv' "$out/${prefix}dependencies.txt"; then
        echo "Unexpected dynamic dependency" >&2
        exit 1
    fi
    nm "$exe" > "$out/${prefix}symbols.txt"
    if grep -Ei ' (_+anv_|_+vk[A-Z]|_+spirv_|_+LLVM[A-Z]|_+nvmtl)' "$out/${prefix}symbols.txt"; then
        echo "Unexpected linked symbols" >&2
        exit 1
    fi

}

run_stage1() {
    local exe=$1 library=$2 prefix=$3 status
    audit_stage1 "$exe" "$prefix"
    ./hacktion counters | tee "$out/${prefix}before.txt"
    status=0
    "$exe" "${@:4}" "$library" || status=$?
    ./hacktion counters | tee "$out/${prefix}after.txt"
    python3 - "$out/${prefix}before.txt" "$out/${prefix}after.txt" <<'PY'
import re, sys

def diagnostics(path):
    text = open(path).read()
    if not re.search(r'\bdispatch_faults=0x0\b', text):
        sys.exit(f"{path}: missing or nonzero dispatch_faults")
    values = dict(re.findall(r'\b(stall|hang):(\d+)/\d+', text))
    if len(values) != 2:
        sys.exit(f"{path}: missing boot diagnostics")
    irq = re.search(r'\bmissed_irq=(\d+)\b', text)
    if not irq:
        sys.exit(f"{path}: missing missed_irq")
    values['missed_irq'] = irq[1]
    return values

if diagnostics(sys.argv[1]) != diagnostics(sys.argv[2]):
    sys.exit("Boot hang/stall or missed_irq counts changed")
PY
    return "$status"
}
