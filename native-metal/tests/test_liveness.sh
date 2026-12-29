#!/bin/bash
# SPDX-License-Identifier: MIT
# Compare sparse and dense data flow on the same BRW CFG, even for tiny
# fixtures. Build a private analysis object without changing the scan binary.
set -euo pipefail
NM_VALIDATE=1
NM_STAGE_DIR=$(mktemp -d /tmp/native-metal-liveness.XXXXXX)
trap 'rm -rf "$NM_STAGE_DIR"' EXIT
source "$(dirname "$0")/../scripts/stage1_common.sh"
b=$(PYTHONPATH=native-metal/scripts python3 -B -c 'from mesa_brw import locate; print(locate(True))')
python3 - "$b" "$out" <<'PY'
import json
from pathlib import Path
import shlex
import sys

build, out = map(Path, sys.argv[1:])
entry = next(e for e in json.loads((build/'compile_commands.json').read_text())
             if e['file'].endswith('/brw_analysis_liveness.cpp'))
code = (build/entry['file']).read_text()
start = code.index('   if (cfg->num_blocks >= 32')
end = code.index('      live_storage =', start)
code = code[:start] + '''
   static thread_local bool reference = false;
   if (!reference && num_vars) {
''' + code[end:]
assert code.count('      compute_sparse();') == 1
code = code.replace('      compute_sparse();', r'''      compute_sparse();
      reference = true;
      brw_live_variables dense(s);
      reference = false;
      for (int i = 0; i < cfg->num_blocks; i++) {
         const auto &d = dense.block_data[i], &a = block_data[i];
         assert(!memcmp(a.livein, d.livein, bitset_words * sizeof(BITSET_WORD)));
         assert(!memcmp(a.liveout, d.liveout, bitset_words * sizeof(BITSET_WORD)));
         assert(a.flag_livein[0] == d.flag_livein[0]);
         assert(a.flag_liveout[0] == d.flag_liveout[0]);
         for (int v = 0; v < num_vars; v++) {
            assert(reaches(i, v) == dense.reaches(i, v));
            assert(reaches(i, v, true) == dense.reaches(i, v, true));
         }
      }
      for (int v = 0; v < num_vars; v++) {
         assert(vars_range[v].start == dense.vars_range[v].start);
         assert(vars_range[v].end == dense.vars_range[v].end);
      }
      fprintf(stderr, "checked %d %d\n", cfg->num_blocks, num_vars);''')
(out/'live.cpp').write_text(code)
cmd = shlex.split(entry['command'])
first = next(i for i, a in enumerate(cmd) if a.startswith('-'))
(out/'live.rsp').write_text(shlex.join(cmd[first:cmd.index('-MD')]))
PY
(cd "$b" && "${cxx[@]}" -isysroot "$sdk" "@$out/live.rsp" -c "$out/live.cpp" -o "$out/live.o")
python3 -B native-metal/tests/mps_air.py "$out"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_mps_lowering.c "$out/live.o" "${objs[@]}" "${libs[@]}" -o "$out/test"
if ! "$out/test" "$out"/*.bc 2>"$out/trace"; then
    tail -20 "$out/trace" >&2
    exit 1
fi
awk '/^checked / { n++; if ($2 >= 32 && $3 > $2 && int(($3+31)/32)*$2 >= 16384) large++ }
     END { print n, "comparisons,", large+0, "large"; exit !large }' "$out/trace"
