#!/bin/bash
# SPDX-License-Identifier: MIT
# Build the same reviewed M1 inputs as the full verifier, without requiring
# the 25G342 KDK, packaging a driver or opening a device.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/build_common.sh
flags=(-arch x86_64 -Wall -Wextra -Werror -O2)
# Corpus tests require Mesa's assertion-enabled ABI, including inside BRW.
NM_VALIDATE=1 source scripts/compiler.sh
"$cc" "${flags[@]}" -std=c11 "${includes[@]}" -UNDEBUG -Ibuild tests/pipeline_relocation.c \
    "${objects[@]}" "${libs[@]}" -o build/pipeline_relocation
build/pipeline_relocation
# The draw encoder references xeComposite even for the triangle fixture.
"${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
    -DNM_GRAPH -c XeMTLDriver/Quad.c -o build/GRAPH.o
objects+=(build/GRAPH.o)
source scripts/encode_batches.sh
python3 -B scripts/sealed_profiles.py
