#!/bin/sh
# SPDX-License-Identifier: MIT
# Only the queries FFmpeg 9.0.2 makes for our pinned static dav1d.
# Reject other packages so host libraries cannot leak into the shipped dylibs.
case "$*" in
  --version) echo "intelxe-dav1d-only"; exit 0 ;;
esac
test -f deps/lib/libdav1d.a || exit 1
case "$*" in
  "--exists --print-errors dav1d >= 1.0.0") exit 0 ;;
  "--cflags dav1d") echo -Ideps/include ;;
  "--libs dav1d") echo deps/lib/libdav1d.a ;;
  "--variable=includedir dav1d") echo deps/include ;;
  *) exit 1 ;;
esac
