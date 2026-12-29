# SPDX-License-Identifier: MIT
# Sourced from verify_abi_and_build.sh. Never run the live submission scripts.
rev=f01e9b07a91f7e7ab730edfbb383b083f146067b
patch="$PWD/../native-metal/patches/mesa-f01e9b0.diff"
key="mesa-$rev-$(shasum -a 256 "$patch" | cut -c1-12)"
targets=(
    src/intel/compiler/{brw/libintel_compiler,gen/libintel_compiler_gen,libintel_compiler_nir}.a
    src/compiler/{nir/libnir,libcompiler}.a
    src/intel/{common/libintel_common,dev/libintel_dev,mda/libmda}.a
    src/intel/isl/{libisl,libisl_tiled_memcpy,libisl_tiled_memcpy_sse41}.a
    src/intel/isl/libisl_per_hw_ver{40,50,60,70,75,80,90,110,120,125,200,300,350}.a
    src/util/{libxmlconfig,libmesa_util,blake3/libblake3}.a
    src/c11/impl/libmesa_util_c11.a
)
# Never run ninja in another job's build tree.
mesa_ready() {
    local file
    [[ -d "$s/include" && -f "$b/compile_commands.json" &&
       -f "$b/meson-info/intro-buildoptions.json" && -f "$b/src/intel/genxml/gen125_pack.h" ]] || return 1
    for file in "${targets[@]}"; do [[ -s "$b/$file" ]] || return 1; done
}
build_type=release
build_dir=build-release
s=/tmp/mesa-brw-src
b=/tmp/mesa-brw-build
if [[ ${NM_VALIDATE:-0} == 1 ]]; then
    build_type=debugoptimized
    build_dir=build-validate
    s="/tmp/native-metal-proto/$key/src"
    b="/tmp/native-metal-proto/$key/$build_dir"
elif ! mesa_ready; then
    s="/tmp/native-metal-proto/$key/src"
    for kind in release validate; do
        b="/tmp/native-metal-proto/$key/build-$kind"
        if mesa_ready; then break; fi
    done
fi
if ! mesa_ready; then
    base="$PWD/build/$key"
    s="$base/src"
    b="$base/$build_dir"
    cache="$HOME/.cache/hacktion-mesa-anv"
    if [[ -x "$cache/venv/bin/meson" ]]; then export PATH="$cache/venv/bin:$PATH"; fi
    if [[ ! -d "$s" ]]; then
        mkdir -p "$base"
        repo=${MESA_REPO:-$cache/mesa.git}
        if ! git -C "$repo" cat-file -e "$rev^{commit}" 2>/dev/null; then
            repo="$base/upstream"
            git init -q "$repo"
            git -C "$repo" fetch --depth=1 https://gitlab.freedesktop.org/mesa/mesa.git "$rev"
        fi
        tmp=$(mktemp -d "$base/source.XXXXXXXX")
        git -C "$repo" archive "$rev" | tar -x -C "$tmp"
        # Without a ceiling, git discovers the outer worktree and silently
        # skips every patch path outside the nested source prefix.
        GIT_CEILING_DIRECTORIES="$base" git -C "$tmp" apply --no-index "$patch"
        mv "$tmp" "$s"
    fi
    if [[ ! -f "$b/build.ninja" ]]; then
        meson setup "$b" "$s" -Dcpp_args=-Wno-c99-designator --buildtype="$build_type" -Dplatforms= -Dvulkan-drivers= \
        -Dgallium-drivers= -Dvulkan-layers= -Dtools= -Dintel-elk=false \
        -Dintel-rt=disabled -Dllvm=disabled -Dglx=disabled -Degl=disabled \
        -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dshared-glapi=disabled \
        -Dperfetto=false -Dbuild-tests=false -Dxmlconfig=disabled -Dexpat=disabled \
        -Dspirv-tools=disabled -Dzstd=disabled -Dzlib=enabled
    fi
    ninja -C "$b" -j "$jobs_limit" src/intel/genxml/gen125_pack.h "${targets[@]}"
fi
echo "Mesa BRW: $b"
python3 - "$b" "${NM_VALIDATE:-0}" > build/mesa.rsp <<'PY'
import json, shlex, sys
opts = {item["name"]: item["value"] for item in
        json.load(open(sys.argv[1] + '/meson-info/intro-buildoptions.json'))}
for name, expected in {"llvm": "disabled", "spirv-tools": "disabled",
                       "vulkan-drivers": [], "gallium-drivers": []}.items():
    if opts.get(name) != expected:
        sys.exit(f"Unexpected Mesa option {name}={opts.get(name)}")
db = json.load(open(sys.argv[1] + '/compile_commands.json'))
cmd = next(e['command'] for e in db if e['file'].endswith('/nir_builder.c'))
defines = [a for a in shlex.split(cmd) if a.startswith('-D')]
if sys.argv[2] == '1' and any(a.split('=')[0] == '-DNDEBUG' for a in defines):
    sys.exit('Mesa validation build must enable assertions')
print(shlex.join(defines))
PY
includes=(-I../native-metal @build/mesa.rsp -isystem "$s/include")
for dir in src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml; do
    includes+=(-isystem "$b/$dir" -isystem "$s/$dir")
done
libs=()
for target in "${targets[@]}"; do libs+=("$b/$target"); done
libs+=(-lc++ -lz)
objects=()
compiler_sources=(air/metallib air/air_bc compiler/air_to_intel compiler/air_render compiler/isa_cache xe_submit/generic_encoder)
for src in "${compiler_sources[@]}"; do
    obj=build/${src##*/}.o
    spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -isystem ../intelxe-mtl/kernel/IntelXe/uapi "${includes[@]}" -c "../native-metal/$src.c" -o "$obj"
    objects+=("$obj")
done
shader() {
    local name=$1 path=$2
    shift 2
    xcrun -sdk macosx metal "$@" -c "$path" -o "build/$name.air"
    xcrun -sdk macosx metallib "build/$name.air" -o "build/$name.metallib"
}
for name in vec_add tri_render tex_blend compositor primitives slm_reduce write_2d hdr_mipmap atomic_hist stencil_mask msaa4x simdgroup_ops func_const tex_array volume dispatch; do
    spawn shader "$name" "../native-metal/tests/$name.metal"
done
spawn shader graph tests/graph.metal -Wall -Wextra -Werror
for ten in 0 1; do
    spawn shader "yuv$ten" ../native-metal/tests/yuv.metal -Wall -Wextra -Werror -DP010=$ten
done
export XE_REFLECT_TAG="xe_${RANDOM}_$$_"
sed -E "s/ (weighted|channels|project|overlay|planes|split)\(/ ${XE_REFLECT_TAG}\1(/" \
    ../native-metal/tests/generic.metal > build/generic.metal
spawn shader generic build/generic.metal -Wall -Wextra -Werror
drain
{
    echo 'static const unsigned char m1_vector[]={'
    xxd -i <build/vec_add.metallib
    echo '}; static const unsigned char m1_triangle[]={'
    xxd -i <build/tri_render.metallib
    echo '};'
} >build/m1_air.inc
