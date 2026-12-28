#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
# A fast-suite subshell inherits the already prepared validation build.
if declare -F stage_build >/dev/null; then return; fi
cd "$(dirname "$0")/../.."
export PATH="$HOME/.local/bin:$PATH"
jobs=${JOBS:-$(sysctl -n hw.ncpu)}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo "Invalid JOBS" >&2; exit 2; }
cc=("$(xcrun -f clang)")
cxx=("$(xcrun -f clang++)")
if [[ ${HACKTION_NO_CCACHE:-0} == 1 ]]; then
    export CCACHE_DISABLE=1
elif command -v ccache >/dev/null; then
    cc=(ccache "${cc[@]}")
    cxx=(ccache "${cxx[@]}")
fi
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
ninja -C "$b" -j "$jobs" src/intel/genxml/gen125_pack.h "${targets[@]}"
out=${NM_STAGE_DIR:-$out}
mkdir -p "$out"
libs=()
for target in "${targets[@]}"; do libs+=("$b/$target"); done
libs+=(-lc++ -lz)

# Match Mesa preprocessor ABI, including NDEBUG and HAVE_*.
python3 - "$b" "$out/defines.rsp" <<'PY'
import json, os, shlex, sys, tempfile
db = json.load(open(sys.argv[1] + '/compile_commands.json'))
cmd = next(e['command'] for e in db if e['file'].endswith('/nir_builder.c'))
with tempfile.NamedTemporaryFile(mode='w', dir=os.path.dirname(sys.argv[2]), delete=False) as rsp:
    print(shlex.join([a for a in shlex.split(cmd) if a.startswith('-D')]), file=rsp)
os.replace(rsp.name, sys.argv[2])
PY
sdk=$(xcrun --sdk macosx --show-sdk-path)
flags=(-isysroot "$sdk" -std=c11 -O2 -Wall -Wextra -Werror)
includes=("@$out/defines.rsp" -isystem "$s/include" -isystem intelxe-mtl/kernel/IntelXe/uapi)
for dir in src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml; do
    includes+=(-isystem "$b/$dir" -isystem "$s/$dir")
done
# Bash 3.2 lacks wait -n. Drain each bounded batch before linking or cleanup.
wait_stage_jobs() {
    local pid failed=0
    if (( ${#pids[@]} )); then
        for pid in "${pids[@]}"; do wait "$pid" || failed=1; done
        pids=()
    fi
    return "$failed"
}

# Each batch owner declares its own pids array.
queue_stage_job() {
    "$@" &
    pids+=("$!")
    if (( ${#pids[@]} == jobs )); then wait_stage_jobs; fi
}

# Stage scripts pass C sources, compiler options, libraries and a final -o.
# Give every invocation a private object directory, also for sanitizer builds.
stage_build() (
    local arg operand=0
    local -a sources=() options=() link=()
    stage_tmp=$(mktemp -d "$out/objects.XXXXXX")
    trap 'rm -rf "$stage_tmp"' EXIT
    for arg in "$@"; do
        if (( operand )); then
            link+=("$arg")
            operand=0
            continue
        fi
        case $arg in
            *.c) sources+=("$arg") ;;
            -framework|-o) link+=("$arg"); operand=1 ;;
            *.o|*.a|-l*) link+=("$arg") ;;
            -fsanitize=*) options+=("$arg"); link+=("$arg") ;;
            *) options+=("$arg") ;;
        esac
    done
    local -a objs=()
    compile_batch "$stage_tmp" "${sources[@]}"
    clang "${objs[@]}" "${link[@]}"
)

compile_objects() {
    local -a options=("${flags[@]}" "${includes[@]}")
    compile_batch "$@"
}

# Caller supplies options and receives the object paths in link order.
compile_batch() {
    local dest=$1 src obj
    local -a pids=()
    shift
    for src in "$@"; do
        obj="${src##*/}"
        obj="$dest/${#objs[@]}-${obj%.*}.o"
        objs+=("$obj")
        queue_stage_job "${cc[@]}" "${options[@]}" -c "$src" -o "$obj"
    done
    wait_stage_jobs
}
objs=()
compile_objects "$out" native-metal/air/{metallib,air_bc}.c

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
    python3 native-metal/tests/check_counters.py --sample | tee "$out/${prefix}before.txt"
    export NM_COUNTER_BASE="$out/${prefix}before.txt"
    python3 native-metal/tests/check_counters.py "$NM_COUNTER_BASE" "$NM_COUNTER_BASE"
    status=0
    "$exe" "${@:4}" "$library" || status=$?
    python3 native-metal/tests/check_counters.py --sample | tee "$out/${prefix}after.txt"
    python3 native-metal/tests/check_counters.py "$NM_COUNTER_BASE" "$out/${prefix}after.txt"
    unset NM_COUNTER_BASE
    return "$status"
}
