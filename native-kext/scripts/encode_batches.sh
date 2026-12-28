# SPDX-License-Identifier: MIT
# Sourced after the offline compiler and layout objects have been built.
"${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
    -c tests/encode_batches.c -o build/encode_batches.o
"$cc" "${flags[@]}" -Wl,-dead_strip build/encode_batches.o "${objects[@]}" "${libs[@]}" \
    -framework IOKit -framework CoreFoundation -o build/encode_batches
build/encode_batches
