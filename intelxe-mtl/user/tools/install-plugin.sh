#!/bin/bash
# SPDX-License-Identifier: MIT
# install.sh: fix32 = fix31 + fix32-vs-fix31.patch (fix31 = fix29b + fix29c-vs-fix29b.patch + fix31-vs-fix29c.patch):
#  the plugin's descriptor set layout has one binding per binding number (0..640; unused numbers descriptorCount 0), so
#  pMutableDescriptorTypeLists[i] belongs to binding number i. ANV reads that array by binding number (radv/nvk and the
#  spec by pBindings index): with the old sparse layout the storage textures at 480-607 were past the list array and ANV
#  sized them for any type, a sampler state each, so every pool held a fifth of its sets (256 -> 51). Now a pool holds
#  what it was made for (256 -> 255); one command buffer of 3000 dispatches: 4 pools / 122 MB of the BAR window instead of
#  7 / 352 MB, 40 ms instead of 116 ms (mtl_pools grow 3000).
# fix31: descriptor pools grow with the need (256 sets first) and no silent drops (an unrecordable draw ends the command
#  buffer with MTLCommandBufferErrorOutOfMemory/Internal; NVMTL_SUBMIT_PARTIAL=1 = old), plus fix29c's staged IOSurface
#  host copies and SURFCENSUS.
# Only the NVMTLDriver.bundle changes. Refuses unsigned or altered files (SHA256SUMS, sigcheck). No WindowServer restart:
# apps load it when they next start, WindowServer at the next login/boot.
#   install.sh           back up the installed bundle (fix31) to ./previous/, then install
#   install.sh --undo    put ./previous/ back (fix31; ~/b580/fix31/install.sh --undo goes on to fix29b)
set -euo pipefail
P=/Library/GPUBundles/NVMTLDriver.bundle
NVMTL_DIR=/Library/GPUBundles/nvmtl
H=$(cd "$(dirname "$0")" && pwd)
B=$H/previous

clone_or_ditto() {
  local src=$1 dst=$2
  sudo rm -rf "$dst"
  sudo cp -cpR "$src" "$dst" 2>/dev/null || { sudo rm -rf "$dst"; sudo ditto "$src" "$dst"; }
}

copy_nvmtl_without_caches() {
  local src=$1 dst=$2 item base
  sudo rm -rf "$dst"
  sudo mkdir -p "$dst"
  for item in "$src"/*; do
    [ -e "$item" ] || continue
    base=${item##*/}
    case "$base" in
      spvcache|aircache|vkpcache) continue ;;
    esac
    sudo cp -cpR "$item" "$dst/$base" 2>/dev/null || sudo ditto "$item" "$dst/$base"
  done
}

install_nvmtl() {
  local src=$1 c
  copy_nvmtl_without_caches "$src" "$NVMTL_DIR.new"
  sudo chown -R root:wheel "$NVMTL_DIR.new"
  if [ -d "$NVMTL_DIR" ]; then
    sudo rm -rf "$NVMTL_DIR.old"
    sudo mv "$NVMTL_DIR" "$NVMTL_DIR.old"
    for c in spvcache aircache vkpcache; do
      if [ -d "$NVMTL_DIR.old/$c" ] && [ ! -L "$NVMTL_DIR.old/$c" ] && [ ! -e "$NVMTL_DIR.new/$c" ]; then
        sudo mv "$NVMTL_DIR.old/$c" "$NVMTL_DIR.new/$c"
      fi
    done
  fi
  sudo mv "$NVMTL_DIR.new" "$NVMTL_DIR"
  sudo rm -rf "$NVMTL_DIR.old"
}

bundle() {
  local mac="$1/Contents/MacOS" m
  for m in "$mac/NVMTLDriver" "$mac/libnvmtl_translate.dylib" "$mac/air-runtime/libLLVM.dylib"; do
    if [[ ! -f "$m" || ! -r "$m" || ! -s "$m" ]]; then
      echo "REFUSED: missing required runtime file $m" >&2
      exit 1
    fi
  done
  local files=("$mac/NVMTLDriver" "$mac/libnvmtl_translate.dylib" "$mac/air-runtime/"*.dylib)
  if [[ -e "$mac/nvmtl-air-dis" || -L "$mac/nvmtl-air-dis" ]]; then
    files+=("$mac/nvmtl-air-dis")
  fi
  for m in "${files[@]}"; do
    "$H/sigcheck" "$m" >/dev/null || { echo "REFUSED: $m is not signed" >&2; exit 1; }
  done
  sudo rm -rf "$P.new" "$P.old"
  clone_or_ditto "$1" "$P.new"
  sudo chown -R root:wheel "$P.new"
  sudo mv "$P" "$P.old"
  sudo mv "$P.new" "$P"
  sudo rm -rf "$P.old"
}
case "${1:-}" in
  --undo) [ -d "$B/NVMTLDriver.bundle" ] || { echo "no $B"; exit 1; }
          bundle "$B/NVMTLDriver.bundle"
          [ -d "$B/nvmtl" ] && install_nvmtl "$B/nvmtl"
          echo "restored $B"; shasum -a 256 "$P/Contents/MacOS/NVMTLDriver"; exit 0 ;;
esac
(cd "$H" && shasum -a 256 -c SHA256SUMS >/dev/null) || { echo "REFUSED: files differ from SHA256SUMS"; exit 1; }
if [ ! -d "$B" ]; then
  mkdir -p "$B"
  clone_or_ditto "$P" "$B/NVMTLDriver.bundle"
  sudo chown -R "$(id -un)" "$B/NVMTLDriver.bundle"
  if [ -d "$H/nvmtl" ] && [ -d "$NVMTL_DIR" ]; then
    copy_nvmtl_without_caches "$NVMTL_DIR" "$B/nvmtl"
    sudo chown -R "$(id -un)" "$B/nvmtl"
  fi
fi
bundle "$H/NVMTLDriver.bundle"
[ -d "$H/nvmtl" ] && install_nvmtl "$H/nvmtl"
shasum -a 256 "$P/Contents/MacOS/NVMTLDriver"
