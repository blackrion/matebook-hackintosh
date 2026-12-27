#!/bin/bash
# SPDX-License-Identifier: MIT
# Each stage owns a fresh build directory. Only mesa.git and clc are cacheable.
# intelxe.diff already includes 0110 (anon_file.c blob a90b874). 0102,
# 0105, 0106, 0108 and 0109 are separate, independently applicable changes.
# Only the full mtl-daily variant applies 0112 (deferred MTL media RCS).
# Post-prod9 release fixes include the 0106 DPB fix.
set -euo pipefail
export LC_ALL=C
unset DYLD_LIBRARY_PATH DYLD_FALLBACK_LIBRARY_PATH DYLD_FRAMEWORK_PATH DYLD_INSERT_LIBRARIES
here=$(cd "$(dirname "$0")" && pwd -P)
pin=f01e9b07a91f7e7ab730edfbb383b083f146067b
ref=$pin
variant= relfix= ufence= brc= source_tree= clc= out=
clc_only=0 fetch_tools=0 jobs=${JOBS:-8}
die() { echo "build-anv: $*" >&2; exit 1; }
usage() {
    cat <<'EOF'
Usage: build-anv.sh [OPTIONS] OUT
  --build-clc-only [--fetch-tools]   Build portable host tools in OUT/clc.
  --variant baseline|mtl-experimental|mtl-daily
                                     intelxe.diff only (default), 0104+0111, or full daily stack.
  --with-release-fixes | --without-release-fixes
                                     Toggle post-prod9 fixes (0102, 0105, 0106, 0108, 0109).
  --with-ufence | --without-ufence     Toggle 0103 + 0104 together.
  --with-mtl-brc | --without-mtl-brc   Toggle 0111 independently.
  --mesa-ref SHA   Only the commit pinned by apply.sh is supported.
  --source DIR     Existing Mesa Git repository. Only committed files are used.
  --clc-dir DIR    Override OUT/clc for either stage.
  --jobs N         Parallel Ninja jobs (default 8).
Use a dedicated OUT outside Git. Full build outputs are OUT/build and OUT/bundle.
First run --build-clc-only --fetch-tools on Intel macOS, or supply llvm-config,
pkg-config (LLVMSPIRVLib, SPIRV-Tools) and glslangValidator on PATH. Both
stages need Python >= 3.10 with Mako, packaging, PyYAML, Meson and Ninja.
The default Mesa stamp is the pinned commit's first ten hex digits.
EOF
}
while [[ $# -gt 0 ]]; do
    case $1 in
        -h|--help) usage; exit 0 ;;
        --build-clc-only) clc_only=1 ;;
        --fetch-tools) fetch_tools=1 ;;
        --with-release-fixes) relfix=1 ;;
        --without-release-fixes) relfix=0 ;;
        --with-ufence) ufence=1 ;;
        --without-ufence) ufence=0 ;;
        --with-mtl-brc) brc=1 ;;
        --without-mtl-brc) brc=0 ;;
        --variant|--mesa-ref|--source|--clc-dir|--jobs)
            [[ $# -gt 1 && -n $2 && $2 != -* ]] || die "$1 requires a value"
            case $1 in
                --variant) variant=$2 ;;
                --mesa-ref) ref=$2 ;;
                --source) source_tree=$2 ;;
                --clc-dir) clc=$2 ;;
                --jobs) jobs=$2 ;;
            esac
            shift ;;
        -*|'') die "unknown argument: $1" ;;
        *) [[ -z $out ]] || die "only one OUT is allowed"; out=$1 ;;
    esac
    shift
done
[[ $ref == "$pin" ]] || die "apply.sh requires Mesa $pin"
[[ $jobs =~ ^[1-9][0-9]*$ ]] || die "--jobs must be positive"
case "$variant" in
    baseline) [[ $relfix != 1 && $ufence != 1 && $brc != 1 ]] || die "baseline only applies intelxe.diff" ;;
    mtl-experimental) ufence=${ufence:-1}; brc=${brc:-1} ;;
    mtl-daily) relfix=${relfix:-1}; ufence=${ufence:-1}; brc=${brc:-1} ;;
    '') ;;
    *) die "invalid variant: $variant" ;;
esac
relfix=${relfix:-0}
ufence=${ufence:-0}
brc=${brc:-0}
variant=baseline
if (( relfix && ufence && brc )); then variant=mtl-daily
elif (( relfix || ufence || brc )); then variant=mtl-experimental
fi
(( !clc_only || (!relfix && !ufence && !brc) )) || die "CLC is shared across variants"
(( clc_only || !fetch_tools )) || die "--fetch-tools requires --build-clc-only"
export MESA_GIT_SHA1_OVERRIDE=${MESA_GIT_SHA1_OVERRIDE:-${ref:0:10}}
[[ $MESA_GIT_SHA1_OVERRIDE =~ ^[a-f0-9]{10,40}$ ]] || die "invalid MESA_GIT_SHA1_OVERRIDE"
[[ -n $out ]] || { usage >&2; exit 2; }
[[ $(uname -s) == Darwin ]] || die "requires macOS"
[[ -z $source_tree || -d $source_tree ]] || die "missing Mesa source: $source_tree"
out=$(python3 -c 'from pathlib import Path; import sys; print(Path(sys.argv[1]).resolve())' "$out")
clc=${clc:-$out/clc}
clc=$(python3 -c 'from pathlib import Path; import sys; print(Path(sys.argv[1]).resolve())' "$clc")
for path in "$out" "$clc"; do
    case $path in /|/Library|/Library/*|/System/*) die "unsafe output path: $path" ;; esac
    parent=$path
    while [[ ! -d $parent ]]; do parent=$(dirname "$parent"); done
    if git -C "$parent" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        die "build outputs must be outside Git: $path"
    fi
done

mkdir -p "$out"
SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
export SDKROOT
export CLANG_MODULE_CACHE_PATH="$out/clang-modules"
if (( clc_only )); then
    src="$out/clc-src" build="$out/clc-build" product=$clc
else
    src="$out/src" build="$out/build" product="$out/bundle"
    for tool in mesa_clc vtn_bindgen2 glslangValidator; do
        [[ -x $clc/$tool ]] || die "missing $clc/$tool (run --build-clc-only first)"
    done
    (cd "$clc" && shasum -a 256 --check --quiet --strict SHA256SUMS.txt)
    [[ $(cat "$clc/mesa-ref") == "$ref" ]] || die "CLC cache is for a different Mesa"
    export PATH="$clc:$PATH"
    mesa_clc --help >/dev/null
    glslangValidator --version >/dev/null
fi
for path in "$src" "$build" "$product"; do
    [[ ! -e $path && ! -L $path ]] || die "use a fresh stage directory: $path"
done
if [[ -z $source_tree ]]; then
    source_tree=$out/mesa.git
    if [[ ! -d $source_tree ]]; then
        fetch_dir=$(mktemp -d "$out/mesa-fetch.XXXXXX")
        git init -q --bare --initial-branch=anv "$fetch_dir"
        git -C "$fetch_dir" fetch --no-tags --depth=1 https://gitlab.freedesktop.org/mesa/mesa.git \
            "${ref}:refs/heads/anv"
        mv "$fetch_dir" "$source_tree"
    fi
fi
git -C "$source_tree" cat-file -e "$ref^{commit}" || die "missing pinned Mesa commit"
git clone -q --no-checkout --no-hardlinks "$source_tree" "$src"
git -C "$src" checkout --quiet --detach "$ref"

set --
if (( relfix )); then set -- "$@" --with-release-fixes; fi
if (( ufence )); then set -- "$@" --with-ufence; fi
if (( brc )); then set -- "$@" --with-mtl-brc; fi
"$here/apply.sh" "$@" "$src"

if (( clc_only )); then
    # Native build. The ANV cross file intentionally disables LLVM and SPIRV-Tools.
    if (( fetch_tools )); then
        [[ $(uname -m) == x86_64 ]] || die "pinned Homebrew bottles require Intel macOS"
        python3 "$here/anv_tools.py" fetch "$out/host"
        export PATH="$out/host/bin:$PATH" PKG_CONFIG_PATH="$out/host/lib/pkgconfig" CMAKE_PREFIX_PATH="$out/host"
    fi
    llvm=$(llvm-config --version)
    translator=$(pkg-config --modversion LLVMSPIRVLib)
    [[ $(cut -d. -f1,2 <<<"$llvm") == "$(cut -d. -f1,2 <<<"$translator")" ]] ||
        die "LLVM $llvm and LLVMSPIRVLib $translator must match major.minor"
    pkg-config --atleast-version=2024.1 SPIRV-Tools || die "need SPIRV-Tools >= 2024.1"
    command -v glslangValidator >/dev/null || die "need glslangValidator >= 12.2"
    meson setup "$build" "$src" --wrap-mode=nofallback \
        -Dbuildtype=release -Db_ndebug=true -Dplatforms= -Dvulkan-drivers= -Dgallium-drivers= -Dvulkan-layers= -Dtools= \
        -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled \
        -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
        -Dperfetto=false -Dbuild-tests=false -Dxmlconfig=disabled -Dexpat=disabled \
        -Dllvm=enabled -Dshared-llvm=enabled -Dspirv-tools=enabled \
        -Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dmesa-clc-bundle-headers=enabled
    ninja -C "$build" -j "$jobs" src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2
    python3 "$here/anv_tools.py" bundle "$build" "$clc"
    echo "$ref" > "$clc/mesa-ref"
    (cd "$clc" && shasum -a 256 mesa_clc vtn_bindgen2 glslangValidator lib/*.dylib llvm-version mesa-ref > SHA256SUMS.txt)
    "$clc/glslangValidator" --version
    "$clc/mesa_clc" --help
    echo "ANV host tools: $clc"
    exit 0
fi

# Xcode 26.6 ld 1267 shuffles the local absolute symbols in
# anv_null_entrypoints.s even with -reproducible. Its bundled ld-classic
# keeps their order, the LC_UUID and the ad-hoc signature stable.
MESA_SRC="$src" BUILD="$build" "$here/configure.sh" --wrap-mode=nofallback \
    -Dcpp_link_args=-Wl,-ld_classic,-reproducible
target=src/intel/vulkan/libvulkan_intel.dylib
ninja -C "$build" -j "$jobs" "$target" src/intel/vulkan/intel_devenv_icd.x86_64.json
mkdir "$product"
lib=$product/libvulkan_intel.dylib
cp "$build/$target" "$lib"
install_name_tool -id /Library/GPUBundles/nvmtl/libvulkan_intel.dylib "$lib"
codesign -f -s - "$lib"
set -- --expect-git "$MESA_GIT_SHA1_OVERRIDE"
if (( ufence )); then set -- "$@" --expect-ufence; fi
if (( brc )); then set -- "$@" --expect-mtl-brc; fi
"$here/verify-anv.sh" "$@" "$lib"
python3 - "$here" "$build" "$product" "$clc" "$ref" "$variant" "$relfix" "$ufence" "$brc" <<'PY'
import hashlib, json, os, subprocess, sys
from pathlib import Path
here, build, out, clc = map(Path, sys.argv[1:5])
ref, variant, relfix, ufence, brc = sys.argv[5:]
icd = json.loads((build / "src/intel/vulkan/intel_devenv_icd.x86_64.json").read_text())
icd["ICD"]["library_path"] = "./libvulkan_intel.dylib"
(out / "intelxe_icd.json").write_text(json.dumps(icd, indent=2) + "\n")
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def version(*cmd):
    return subprocess.check_output(cmd, text=True).splitlines()[0]
patches = [here / "intelxe.diff"]
seq = (["0102"] if int(relfix) else []) + (["0103", "0104"] if int(ufence) else []) + \
      (["0105", "0106", "0108", "0109"] if int(relfix) else []) + (["0111"] if int(brc) else [])
if variant == "mtl-daily":
    seq.append("0112")
for n in seq:
    patches += sorted((here / "patches").glob(n + "-*.patch"))
meta = {
    "mesa_ref": ref, "mesa_git_sha1_override": os.environ["MESA_GIT_SHA1_OVERRIDE"][:10],
    "repository_commit": version("git", "-C", here, "rev-parse", "HEAD"),
    "variant": variant, "with_release_fixes": bool(int(relfix)),
    "with_deferred_media_companions": variant == "mtl-daily",
    "with_ufence": bool(int(ufence)), "with_mtl_brc": bool(int(brc)),
    "patch_sha256": {p.name: sha(p) for p in patches},
    "llvm": (clc / "llvm-version").read_text().strip(), "clc_manifest_sha256": sha(clc / "SHA256SUMS.txt"),
    "meson": version("meson", "--version"), "ninja": version("ninja", "--version"),
    "clang": version("clang", "--version"), "linker": "ld-classic",
    "sdk": version("xcrun", "--sdk", "macosx", "--show-sdk-build-version"),
    "sha256": sha(out / "libvulkan_intel.dylib"),
}
(out / "build-meta.json").write_text(json.dumps(meta, indent=2, sort_keys=True) + "\n")
PY
(cd "$product" && shasum -a 256 libvulkan_intel.dylib intelxe_icd.json build-meta.json > SHA256SUMS.txt)
echo "Signed ANV bundle: $product"
