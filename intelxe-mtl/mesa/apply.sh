#!/bin/sh
# SPDX-License-Identifier: MIT
# apply.sh [--with-release-fixes] [--with-ufence] [--with-mtl-brc] <mesa-checkout>.
# Without options, reproduce the released prod9 tree (`intelxe.diff`, which already carries 0110).
# --with-release-fixes adds the post-prod9 bugfix/perf series (0102, 0105, 0106, 0108, 0109),
# including the 0106 H.264/H.265 DPB slot bounds fix required for FFmpeg 9.0.2 decode parity.
#   git clone https://gitlab.freedesktop.org/mesa/mesa.git && git -C mesa checkout f01e9b07a91f7e7ab730edfbb383b083f146067b
#   mesa/apply.sh mesa
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
with_release_fixes=0
with_ufence=0
with_mtl_brc=0
checkout=
usage() {
    echo "usage: apply.sh [--with-release-fixes] [--with-ufence] [--with-mtl-brc] <mesa-checkout at f01e9b07a91>" >&2
    exit 2
}
for arg in "$@"; do
    case "$arg" in
        --with-release-fixes) with_release_fixes=1 ;;
        --with-ufence) with_ufence=1 ;;
        --with-mtl-brc) with_mtl_brc=1 ;;
        -*|'') usage ;;
        *) [ -z "$checkout" ] || usage; checkout=$arg ;;
    esac
done
[ -n "$checkout" ] || usage
cd "$checkout"
[ "$(git rev-parse HEAD 2>/dev/null)" = f01e9b07a91f7e7ab730edfbb383b083f146067b ] || { echo "the checkout is not at f01e9b07a91" >&2; exit 1; }
patch -p1 -s < "$HERE/intelxe.diff"
if [ "$with_release_fixes" = 1 ]; then
    patch -p1 -s < "$HERE/patches/0102-util-disk_cache-keep-the-cache-for-processes-whose-real-user-is-root-on-macOS.patch"
fi
if [ "$with_ufence" = 1 ]; then
    # 0104 consumes the three ANV blobs produced by 0103. 0102 only touches disk_cache_os.c.
    patch -p1 -s < "$HERE/patches/0103-anv-VK_EXT_memory_priority-as-a-recorded-hint.patch"
    patch -p1 -s < "$HERE/patches/0104-anv-xe-user-fence-completion-ANV_UFENCE.patch"
fi
if [ "$with_release_fixes" = 1 ]; then
    patch -p1 -s < "$HERE/patches/0105-anv-descriptor-buffers-no-per-set-surface-state-on-LSC-platforms.patch"
    patch -p1 -s < "$HERE/patches/0106-anv-video-decode-DPB-slot-indices-never-corrupt-the-stack-or-stop-the-client.patch"
    patch -p1 -s < "$HERE/patches/0108-anv-state-cache-perf-fix-for-zink.patch"
    patch -p1 -s < "$HERE/patches/0109-anv-descriptor-buffers-reload-set-offsets-a-layout-without-the-stage-left.patch"
fi
if [ "$with_mtl_brc" = 1 ]; then
    git apply "$HERE/patches/0111-anv-mtl-huc-brc.patch"
fi
# The full daily variant also defers the spare RCS on 7D55 media devices.
if [ "$with_release_fixes$with_ufence$with_mtl_brc" = 111 ]; then
    git apply "$HERE/patches/0112-anv-mtl-defer-media-companions.patch"
fi
# an empty generated header the diff cannot carry
mkdir -p src/intel/blorp/stub && : > src/intel/blorp/stub/blorp_shaders.h
echo "patched: now run $HERE/configure.sh with MESA_SRC=$(pwd)"
