#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate compile_commands.json for clangd by running a real build under capture.

  tools/clangd/gen.py kernel            # kernel/IntelXe/build.py (IntelXe + IntelXeFB)
  tools/clangd/gen.py -- CMD [ARGS...]  # any build script (app/build.sh, zink-gl/cgl/build.sh ...)
  tools/clangd/gen.py --clear kernel    # drop previous entries first

The build runs with tools/clangd/shim first in PATH; the shim records each
clang/clang++/xcrun compile command and execs the real tool. The recorded
commands are merged into <repo>/compile_commands.json, keyed by source file,
so each area can be regenerated independently without dropping the others.

The file is a build artifact: it is gitignored and never checked in.
"""
import json
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent          # tools/clangd
REPO = HERE.parent.parent                       # intelxe-mtl
SHIM = HERE / 'shim'
DB = REPO / 'compile_commands.json'

PRESETS = {
    'kernel': ['python3', str(REPO / 'kernel/IntelXe/build.py')],
    'zink-gl': ['sh', str(REPO / 'zink-gl/cgl/build.sh'), 'x86_64', str(REPO / 'build/clangd-capture/zink')],
}


def main():
    args = sys.argv[1:]
    clear = '--clear' in (args[:args.index('--')] if '--' in args else args)
    if clear:
        args.remove('--clear')
    if '--' in args:
        i = args.index('--')
        cmd = args[i + 1:]
        if not cmd:
            sys.exit('Expected a build command after --')
    elif args and args[0] in PRESETS:
        cmd = PRESETS[args[0]] + args[1:]
    else:
        sys.exit(__doc__)

    entries = {}
    if DB.is_file() and not clear:
        try:
            for e in json.loads(DB.read_text()):
                entries[e['file']] = e
        except (OSError, ValueError, KeyError, TypeError) as exc:
            sys.exit(f'Cannot merge {DB}: {exc}. Check the file or use --clear.')

    with tempfile.NamedTemporaryFile(prefix='clangd-capture-', suffix='.jsonl', delete=False) as tf:
        log = tf.name
    env = dict(os.environ)
    env['CLANGD_CAPTURE_LOG'] = log
    env['PATH'] = str(SHIM) + os.pathsep + env.get('PATH', '')
    try:
        import subprocess
        rc = subprocess.run(cmd, env=env).returncode
        new = 0
        for line in open(log):
            line = line.strip()
            if not line:
                continue
            e = json.loads(line)
            if e['file'] not in entries:
                new += 1
            entries[e['file']] = e
    finally:
        os.unlink(log)

    DB.write_text(json.dumps(sorted(entries.values(), key=lambda e: e['file']), indent=1) + '\n')
    print(f'{DB}: {len(entries)} entries ({new} new), build exit {rc}')
    return rc


if __name__ == '__main__':
    sys.exit(main())
