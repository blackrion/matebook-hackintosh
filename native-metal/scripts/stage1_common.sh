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
if [[ ${NM_VALIDATE:-0} == 1 ]]; then out="$out/skylight"; fi
out=${NM_STAGE_DIR:-$out}
mkdir -p "$out"
# Only builds sharing an output directory share this lock.
exec 9<"$out"
python3 -B -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX)'
brw=$(python3 -B native-metal/scripts/mesa_brw.py "$out/defines.rsp" "$jobs" "${NM_VALIDATE:-0}")
libs=()
while IFS= read -r lib; do libs+=("$lib"); done <<< "$brw"
libs+=(-lc++ -lz)
sdk=$(xcrun --sdk macosx --show-sdk-path)
flags=(-isysroot "$sdk" -std=c11 -O2 -Wall -Wextra -Werror)
includes=("@$out/defines.rsp")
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
