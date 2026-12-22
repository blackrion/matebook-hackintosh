#!/bin/sh
# SPDX-License-Identifier: MIT
# Call graph for C sources (GNU cflow), for agents reading driver and test C code.
#
# GNU cflow parses C only. The kext itself is C++ (.cpp/.h): for those use clangd
# (tools/clangd) or read the source directly; cflow is for the C side - kernel/HybridPM/hpmstat.c,
# kernel/IntelXe/tests/*.c, user/tests/**.c, vulkan/src, zink-gl/cgl (boot.c, intelxegl.c), FFmpeg patches.
#
#   tools/cflow/graph.sh FILE.c ...              call tree (what each function calls)
#   tools/cflow/graph.sh -r FILE.c ...           reverse (who calls each function)
#   tools/cflow/graph.sh --depth=2 FILE.c ...    limit expansion depth
#   tools/cflow/graph.sh -I DIR FILE.c ...       extra include dir
#   tools/cflow/graph.sh -q FILE.c ...           quiet: no redefinition chatter
#
# All flags are passed straight to cflow; output is cflow's --brief format
# (function signature + file:line, callees indented under it).
set -eu
if ! command -v cflow >/dev/null 2>&1; then
  echo "cflow not found: brew install cflow" >&2
  exit 127
fi
if [ "$#" -eq 0 ]; then
  echo 'Usage: graph.sh [cflow options] FILE.c ... (use - for stdin)' >&2
  exit 2
fi
exec cflow --brief "$@"
