#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""compile_commands.json capture shim for clangd.

Wrappers in tools/clangd/shim/{clang,clang++,xcrun} invoke this with the wrapper
name as the first argument. While CLANGD_CAPTURE_LOG is set, every real
single-unit compile command is appended to that log as one JSON line; then the
real tool is exec'd with the original arguments, so the build behaves exactly
as without the shim.

Nothing here edits or reorders compiler arguments: what lands in
compile_commands.json is what the build actually ran.
"""
import json
import os
import subprocess
import sys

SRC_EXT = ('.c', '.cc', '.cpp', '.cxx', '.m', '.mm', '.C', '.cp', '.c++')
# xcrun options that are queries rather than "run this tool"
XC_QUERY = ('-f', '--find', '-r', '--run', '-l', '--log', '-v', '--verbose',
            '--show-sdk-path', '--show-sdk-version', '--show-sdk-platform-path',
            '--show-sdk-platform-version', '--show-toolchain-version')


def xcrun_split(args):
    """xcrun [own options] TOOL [tool args...] -> (tool, tool_args, own_options)."""
    prefix, i = [], 0
    while i < len(args):
        a = args[i]
        if a in ('-sdk', '--sdk', '-toolchain', '--toolchain'):
            prefix += args[i:i + 2]
            i += 2
        elif a in XC_QUERY or a.startswith('--show-sdk'):
            return None, None, prefix
        elif a.startswith('-'):
            prefix.append(a)
            i += 1
        else:
            return a, args[i + 1:], prefix
    return None, None, prefix


def xcrun_find(tool, prefix):
    try:
        p = subprocess.check_output(['/usr/bin/xcrun'] + prefix + ['-f', tool],
                                    stderr=subprocess.DEVNULL)
        return p.decode().strip() or None
    except Exception:
        return None


def record(log, directory, compiler, args):
    src, out = None, None
    for i, a in enumerate(args):
        if a == '-o' and i + 1 < len(args):
            out = args[i + 1]
        if a == '-c' and i + 1 < len(args) and args[i + 1].endswith(SRC_EXT):
            src = args[i + 1]
    if src is None and '-c' in args:
        # find the source next to -c even when options sit between them
        for a in args:
            if a.endswith(SRC_EXT) and not a.startswith('-'):
                src = a
                break
    if src is None:
        cands = [a for a in args if a.endswith(SRC_EXT) and not a.startswith('-')]
        if len(cands) == 1 and '-c' not in args:
            src = cands[0]  # single-source compile-and-link (clang -o x a.c)
    if src is None or '-E' in args or '-M' in args or '-MM' in args:
        return
    if not os.path.isabs(src):
        src = os.path.join(directory, src)
    entry = {'directory': directory, 'file': os.path.realpath(src),
             'arguments': [compiler] + list(args)}
    if out:
        entry['output'] = out if os.path.isabs(out) else os.path.join(directory, out)
    with open(log, 'a') as f:
        f.write(json.dumps(entry) + '\n')


def main():
    if len(sys.argv) < 2:
        sys.exit('capture.py: usage: capture.py NAME ARGS... (use the wrappers in tools/clangd/shim/)')
    name = os.path.basename(sys.argv[1])
    argv = sys.argv[2:]
    directory = os.getcwd()
    log = os.environ.get('CLANGD_CAPTURE_LOG')

    if name == 'xcrun':
        tool, rest, prefix = xcrun_split(argv)
        real = ['/usr/bin/xcrun'] + argv
        if log and tool in ('clang', 'clang++') and rest is not None:
            record(log, directory, xcrun_find(tool, prefix) or tool, rest)
    elif name in ('clang', 'clang++'):
        real_path = '/usr/bin/' + name
        if not os.path.exists(real_path):
            real_path = xcrun_find(name, []) or name
        if log:
            record(log, directory, real_path, argv)
        real = [real_path] + argv
    else:
        sys.exit('capture.py: invoked as %r; use the wrappers in tools/clangd/shim/' % name)

    try:
        os.execv(real[0], real)
    except OSError as e:
        sys.exit('capture.py: cannot run %s: %s' % (real[0], e))


if __name__ == '__main__':
    main()
