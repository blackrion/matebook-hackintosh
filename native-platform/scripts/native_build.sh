# SPDX-License-Identifier: MIT
# Sourced by Bash 3.2 build scripts. Keep the linker outside ccache.
export PATH="$PATH:$HOME/.local/bin"
SDKROOT=$(xcrun --show-sdk-path)
export SDKROOT
native_cc=$(xcrun -f clang)
native_cxx=$(xcrun -f clang++)
native_compile() {
    if [[ ${HACKTION_NO_CCACHE:-0} != 1 ]] && command -v ccache >/dev/null; then
        ccache "$@"
    else
        "$@"
    fi
}

native_jobs=${HACKTION_JOBS:-$(sysctl -n hw.activecpu)}
[[ $native_jobs =~ ^[1-9][0-9]*$ ]] || { echo 'Invalid HACKTION_JOBS' >&2; exit 64; }
if (( native_jobs > 8 )); then native_jobs=8; fi
native_pids=()
native_wait() {
    local pid failed=0
    if (( ${#native_pids[@]} == 0 )); then return 0; fi
    for pid in "${native_pids[@]}"; do
        wait "$pid" || failed=1
    done
    native_pids=()
    return "$failed"
}
native_queue() {
    ( set -e; "$@" ) &
    native_pids+=("$!")
    if (( ${#native_pids[@]} >= native_jobs )); then native_wait; fi
}

# Split the flags used by these host tests into compile and link steps.
# Objects live outside signed bundles and are private to this invocation.
native_binary() (
    set -e
    local compiler=$1 output file obj
    shift
    local -a sources compile link objects
    sources=() compile=() link=() objects=()
    while (( $# )); do
        case $1 in
            -o) output=$2; shift ;;
            *.c|*.cpp) sources+=("$1") ;;
            -framework) link+=("$1" "$2"); shift ;;
            -bundle|-Wl,*) link+=("$1") ;;
            -arch) compile+=("$1" "$2"); link+=("$1" "$2"); shift ;;
            -fsanitize=*|-g) compile+=("$1"); link+=("$1") ;;
            *) compile+=("$1") ;;
        esac
        shift
    done
    # Bash 3.2 unwinds locals before EXIT on an errexit path. This subshell owns scratch.
    scratch=$(mktemp -d /tmp/native-objects.XXXXXXXX)
    trap 'rm -rf "$scratch"' EXIT
    for file in "${sources[@]}"; do
        obj=$scratch/${#objects[@]}.o
        objects+=("$obj")
        native_compile "$compiler" "${compile[@]}" -c "$file" -o "$obj"
    done
    link+=(-o "$output")
    "$compiler" "${objects[@]}" "${link[@]}"
)
