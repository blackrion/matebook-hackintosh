# SPDX-License-Identifier: MIT
# Bash 3.2 (system bash) has no wait -n. Drain bounded batches in input
# order, including all outstanding writers on failure.
export PATH="$HOME/.local/bin:$PATH"
cc=$(xcrun -f clang)
cxx=$(xcrun -f clang++)
SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
export SDKROOT
compile_c=("$cc")
compile_cpp=("$cxx")
if [[ ${HACKTION_NO_CCACHE:-0} != 1 ]] && command -v ccache >/dev/null; then
    compile_c=(ccache "$cc")
    compile_cpp=(ccache "$cxx")
else
    export CCACHE_DISABLE=1
fi
cpus=$(sysctl -n hw.ncpu)
jobs_limit=${JOBS:-$cpus}
[[ $jobs_limit =~ ^[1-9][0-9]*$ ]] || { echo 'Invalid JOBS' >&2; exit 2; }
if (( jobs_limit > cpus )); then jobs_limit=$cpus; fi
if (( jobs_limit > 8 )); then jobs_limit=8; fi
mkdir -p build
# Bash 3.2 keeps this open across the build and any outstanding writers.
exec 9<build
python3 -B -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX)'
job_dir=$(mktemp -d "$PWD/build/jobs.XXXXXXXX")
pids=()
drain() {
    local i rc=0
    for i in "${!pids[@]}"; do
        wait "${pids[i]}" || rc=$?
        cat "$job_dir/$i"
    done
    pids=()
    return "$rc"
}
cleanup_jobs() {
    drain || :
    rm -rf "$job_dir"
}
trap cleanup_jobs EXIT
spawn() {
    (set -e; "$@") >"$job_dir/${#pids[@]}" 2>&1 &
    pids+=("$!")
    if (( ${#pids[@]} >= jobs_limit )); then drain; fi
}
host_tests() {
    python3 -B scripts/host_tests.py "$jobs_limit" "$cc" "$cxx" "$1" "$job_dir"
}
