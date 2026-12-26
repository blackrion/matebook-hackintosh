#!/bin/bash
# SPDX-License-Identifier: MIT
# Stage exactly the signed deliverables and the matching, rebuildable sources.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd -P)
out=${1:?usage: stage-stack.sh OUT STAGE LIB_SUBDIR}
stage=${2:?}
libs="$stage/${3:?}"
bins="$stage/bin"
src="$stage/sources/videotoolbox"
(cd "$out" && shasum -a 256 -c SHA256SUMS)
mkdir -p "$libs" "$bins" "$src"/{cache,ffmpeg,encoder,tests}
for name in libavcodec.63.dylib libavutil.61.dylib libintelxeav1dec.dylib libintelxevenc.dylib; do
    install -m 0755 "$out/$name" "$libs/$name"
    cmp "$out/$name" "$libs/$name"
done
for name in vtdec vtencq vtenctest; do
    install -m 0755 "$out/$name" "$bins/$name"
    cmp "$out/$name" "$bins/$name"
done
"$here/verify-stack.sh" "$libs" "$bins"

# The same cache is available on a prefix hit, even without an extracted tree.
cp "$out/cache/"{ffmpeg-9.0.2,dav1d-1.5.2}.tar.xz "$src/cache/"
tar -xOf "$src/cache/ffmpeg-9.0.2.tar.xz" ffmpeg-9.0.2/COPYING.LGPLv2.1 > "$src/COPYING.LGPLv2.1"
tar -xOf "$src/cache/dav1d-1.5.2.tar.xz" dav1d-1.5.2/COPYING > "$src/COPYING.dav1d"
cp "$here/../LICENSE" "$here/"{README.md,build-stack.sh,build.sh,verify-stack.sh,*.c,*.h} "$src/"
cp "$here/ffmpeg/"{*.sh,*.patch} "$src/ffmpeg/"
cp "$here/encoder/"{build.sh,*.c,*.h,vtenctest.m} "$src/encoder/"
cp "$here/tests/"{pickdev.h,stack_smoke.c,vtdec.m,vtencq.m,mtl_media_gate.py,mtl-rate-control.md,trace_rc.c} "$src/tests/"
