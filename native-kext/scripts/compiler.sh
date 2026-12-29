# SPDX-License-Identifier: MIT
# Sourced from the Kext build and its offline fixture generator.
brw=$(python3 -B ../native-metal/scripts/mesa_brw.py build/mesa.rsp "$jobs_limit" "${NM_VALIDATE:-0}")
includes=(-I../native-metal @build/mesa.rsp)
libs=()
while IFS= read -r lib; do libs+=("$lib"); done <<< "$brw"
libs+=(-lc++ -lz)
objects=()
compiler_sources=(air/metallib air/air_bc compiler/air_to_intel compiler/air_render compiler/isa_cache xe_submit/generic_encoder)
for src in "${compiler_sources[@]}"; do
    obj=build/${src##*/}.o
    spawn "${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -c "../native-metal/$src.c" -o "$obj"
    objects+=("$obj")
done
shader() {
    local name=$1 path=$2
    shift 2
    xcrun -sdk macosx metal "$@" -c "$path" -o "build/$name.air"
    xcrun -sdk macosx metallib "build/$name.air" -o "build/$name.metallib"
}
for name in vec_add tri_render tex_blend compositor slm_reduce msaa4x; do
    spawn shader "$name" "../native-metal/tests/$name.metal"
done
spawn shader generic ../native-metal/tests/generic.metal -Wall -Wextra -Werror
drain
{
    echo 'static const unsigned char m1_vector[]={'
    xxd -i <build/vec_add.metallib
    echo '}; static const unsigned char m1_triangle[]={'
    xxd -i <build/tri_render.metallib
    echo '};'
} >build/m1_air.inc
