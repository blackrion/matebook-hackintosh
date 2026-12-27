# SPDX-License-Identifier: MIT
# Sourced from verify_abi_and_build.sh. Never run the live submission scripts.
b=/tmp/mesa-brw-build
s=/tmp/mesa-brw-src
python3 - "$b" > build/mesa.rsp <<'PY'
import json, shlex, sys
opts = {item["name"]: item["value"] for item in
        json.load(open(sys.argv[1] + '/meson-info/intro-buildoptions.json'))}
for name, expected in {"llvm": "disabled", "spirv-tools": "disabled",
                       "vulkan-drivers": [], "gallium-drivers": []}.items():
    if opts.get(name) != expected:
        sys.exit(f"Unexpected Mesa option {name}={opts.get(name)}")
db = json.load(open(sys.argv[1] + '/compile_commands.json'))
cmd = next(e['command'] for e in db if e['file'].endswith('/nir_builder.c'))
print(shlex.join([a for a in shlex.split(cmd) if a.startswith('-D')]))
PY
includes=(-I../native-metal @build/mesa.rsp -isystem "$s/include")
for dir in src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml; do
    includes+=(-isystem "$b/$dir" -isystem "$s/$dir")
done
libs=(
    "$b"/src/intel/compiler/{brw/libintel_compiler,gen/libintel_compiler_gen,libintel_compiler_nir}.a
    "$b"/src/compiler/{nir/libnir,libcompiler}.a
    "$b"/src/intel/{common/libintel_common,dev/libintel_dev,mda/libmda}.a
    "$b"/src/intel/isl/{libisl,libisl_tiled_memcpy,libisl_tiled_memcpy_sse41}.a
    "$b"/src/intel/isl/libisl_per_hw_ver*.a
    "$b"/src/util/{libxmlconfig,libmesa_util,blake3/libblake3}.a
    "$b"/src/c11/impl/libmesa_util_c11.a -lc++ -lz
)
objects=()
for src in air/metallib air/air_bc compiler/air_to_intel compiler/air_render compiler/isa_cache; do
    obj=build/${src##*/}.o
    xcrun clang "${flags[@]}" -std=c11 "${includes[@]}" -c "../native-metal/$src.c" -o "$obj"
    objects+=("$obj")
done
for name in vec_add tri_render tex_blend compositor primitives slm_reduce write_2d hdr_mipmap atomic_hist stencil_mask msaa4x simdgroup_ops func_const tex_array volume dispatch; do
    xcrun -sdk macosx metal -c "../native-metal/tests/$name.metal" -o "build/$name.air"
    xcrun -sdk macosx metallib "build/$name.air" -o "build/$name.metallib"
done
xcrun -sdk macosx metal -Wall -Wextra -Werror -c tests/graph.metal -o build/graph.air
xcrun -sdk macosx metallib build/graph.air -o build/graph.metallib
for ten in 0 1; do
    xcrun -sdk macosx metal -Wall -Wextra -Werror -DP010=$ten -c ../native-metal/tests/yuv.metal -o build/yuv$ten.air
    xcrun -sdk macosx metallib build/yuv$ten.air -o build/yuv$ten.metallib
done
for ten in 0 1; do
    printf '"%s",\n' "$(shasum -a 256 build/yuv$ten.metallib | cut -d' ' -f1)"
done > build/yuv_hashes.inc
