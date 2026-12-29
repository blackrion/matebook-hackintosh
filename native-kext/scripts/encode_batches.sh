# SPDX-License-Identifier: MIT
# Sourced after the offline compiler objects have been built.
"${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" \
    -Ibuild -c tests/encode_batches.c -o build/encode_batches.o
"$cc" "${flags[@]}" -Wl,-dead_strip build/encode_batches.o "${objects[@]}" "${libs[@]}" \
    -o build/encode_batches
build/encode_batches
