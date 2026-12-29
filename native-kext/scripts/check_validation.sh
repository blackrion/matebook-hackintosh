# SPDX-License-Identifier: MIT
validate_metal() {
    local name=$1 rc=0
    shift
    local log="build/validation-$name"
    XE_CHECK_COMMAND_ORDER=1 MTL_DEBUG_LAYER=1 MTL_DEBUG_LAYER_ERROR_MODE=nslog "$@" >"$log.out" 2>"$log.err" || rc=$?
    if (( rc )) || [[ -s $log.err ]] ||
        grep -Ei 'validation (error|warning)|warning:|error:|encoding in progress|uncommitted command buffer|is not a MTL|failed assertion' "$log.out"; then
        cat "$log.out" "$log.err" >&2
        return 1
    fi
    echo "Metal API Validation: $name clean"
}
validate_metal abi build/verify_metal "$bundle" 25G342
