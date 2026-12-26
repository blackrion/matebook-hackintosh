#!/usr/bin/env python3
"""Build SPVPACK1 from trusted AIR inputs, or inspect an archive without loading a plugin."""
import argparse
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile

HEADER = struct.Struct('<8sIIQIIQQQ160s32s32s')
LIB = struct.Struct('<32sQQII')
ENTRY = struct.Struct('<32sBBHIIIQIIQIIQII')
LIMIT = 256 << 20
STAGES = ('vertex', 'fragment', 'kernel', 'mesh', 'object', 'visible')
COMPLETE, LINK, TILE, MESH, BYVAL, GRID, REFL, FC = (1 << i for i in range(8))
AIR = bytes.fromhex('dec0170b')
SPV = bytes.fromhex('03022307')


def sha(data):
    return hashlib.sha256(data).digest()


def encode(obj):
    return json.dumps(obj, sort_keys=True, separators=(',', ':')).encode()


def check(ok, message):
    if not ok:
        raise ValueError(message)


def archive(libs, entries, tag, nvpc=bytes(32)):
    tag = tag.encode('ascii')
    check(0 < len(tag) < 160 and b'\0' not in tag, 'invalid tag')
    eo = HEADER.size + len(libs) * LIB.size
    po = eo + len(entries) * ENTRY.size
    tables, data = bytearray(), bytearray()

    def add(blob):
        if not blob:
            return 0, 0, 0
        data.extend(bytes(-len(data) % 4))
        off = po + len(data)
        check(off + len(blob) <= LIMIT, 'pack exceeds 256 MiB')
        data.extend(blob)
        return off, len(blob), 0

    for key, rec in sorted(libs.items()):
        tables.extend(LIB.pack(key, rec['length'], *add(encode(rec))))
    for (key, stage), (grid, flags, maximum, static, spv, refl, fc) in sorted(entries.items()):
        tables.extend(ENTRY.pack(key, stage, grid, 0, flags, maximum, static,
                                 *add(spv), *add(refl), *add(fc)))
    body = tables + data
    return HEADER.pack(b'SPVPACK1', 1, 0, HEADER.size + len(body), len(libs), len(entries),
                       HEADER.size, eo, po, tag, nvpc, sha(body)) + body


def verify(data, expected_tag=None):
    check(HEADER.size <= len(data) <= LIMIT, 'invalid size')
    magic, version, flags, size, nl, ne, lo, eo, po, raw, nvpc, digest = HEADER.unpack_from(data)
    check((magic, version, flags, size) == (b'SPVPACK1', 1, 0, len(data)), 'invalid header')
    tag = raw.partition(b'\0')[0].decode('ascii')
    check(tag and b'\0' in raw and (expected_tag is None or tag == expected_tag), 'invalid tag')
    check(not ((lo | eo) & 7) and HEADER.size <= lo and lo + nl * LIB.size <= eo and
          eo + ne * ENTRY.size <= po <= size, 'invalid tables')
    check(sha(memoryview(data)[lo:]) == digest, 'content digest mismatch')

    def take(off, n, pad):
        check(not pad and ((n and po <= off <= size - n) or (not n and not off)), 'invalid slice')
        return data[off:off+n]

    prev = None
    for i in range(nl):
        key, length, off, n, pad = LIB.unpack_from(data, lo + i * LIB.size)
        check(prev is None or key > prev, 'library order')
        prev = key
        rec = json.loads(take(off, n, pad))
        check(isinstance(rec, dict) and rec.get('v') == 1 and length and rec.get('length') == length
              and isinstance(rec.get('blobs'), list) and rec['blobs'] and isinstance(rec.get('externs'), list)
              and all(isinstance(x, str) for x in rec['externs']), 'invalid library index')
        for blob in rec['blobs']:
            check(isinstance(blob, list) and len(blob) == 3, 'invalid blob record')
            pos, name, stage = blob
            check(isinstance(pos, int) and 0 <= pos <= length - 20 and stage in STAGES and name and
                  (isinstance(name, str) if stage != 'visible' else isinstance(name, list) and
                   all(isinstance(s, str) and s for s in name)), 'invalid blob')
    prev = None
    complete = 0
    for i in range(ne):
        key, stage, grid, reserved, f, _, _, *s = ENTRY.unpack_from(data, eo + i * ENTRY.size)
        check(prev is None or (key, stage) > prev, 'entry order')
        prev = key, stage
        check(1 <= stage <= 6 and grid <= 1 and not reserved and f <= 255, 'invalid entry')
        spv, refl, fc = (take(*s[j:j+3]) for j in (0, 3, 6))
        check(not spv or (len(spv) >= 20 and not ((s[0] | len(spv)) & 3) and spv.startswith(SPV)), 'invalid SPIR-V')
        check(bool(f & REFL) == bool(refl) and bool(f & FC) == bool(fc), 'metadata flags')
        if refl:
            obj = json.loads(refl)
            check(isinstance(obj, dict) and obj, 'invalid reflection')
        if fc:
            rows = json.loads(fc)
            check(isinstance(rows, list) and all(isinstance(r, dict) and isinstance(r.get('name'), str)
                  and isinstance(r.get('type'), str) and isinstance(r.get('index'), int)
                  and isinstance(r.get('required'), bool) for r in rows), 'invalid constants')
        if f & COMPLETE:
            check(stage <= 3 and not f & (LINK | TILE | MESH | BYVAL) and spv and refl and f & GRID,
                  'incomplete fast path')
            complete += 1
    return dict(entry_count=ne, lib_count=nl, complete_count=complete, deferred_count=ne-complete,
                translator_tag=tag, nvpc_manifest_sha256=nvpc.hex(), content_sha256=digest.hex())


class Runtime:
    def __init__(self, plugin):
        root = plugin / 'Contents/MacOS'
        self.x = c.CDLL(str(root / 'libnvmtl_translate.dylib'))
        self.llvm = c.CDLL(str(root / 'air-runtime/libLLVM.dylib'))
        p, n, u = c.c_void_p, c.c_size_t, c.c_uint
        for name in ('nvmtl_translate', 'nvmtl_reflect'):
            getattr(self.x, name).argtypes = [c.c_char_p, c.c_char_p, c.POINTER(p), c.POINTER(n), p, n]
        self.free = getattr(self.x, 'nvmtl_translate_free', None) or self.x.nvmtl_free
        self.free.argtypes = [p, n]
        self.free.restype = None
        for name, result, args in [
            ('ContextCreate', p, []), ('ContextDispose', None, [p]),
            ('CreateMemoryBufferWithMemoryRangeCopy', p, [c.c_char_p, n, c.c_char_p]),
            ('DisposeMemoryBuffer', None, [p]), ('ParseBitcodeInContext2', c.c_int, [p, p, c.POINTER(p)]),
            ('PrintModuleToString', p, [p]), ('DisposeMessage', None, [p]), ('DisposeModule', None, [p]),
            ('GetModuleDataLayout', p, [p]), ('GetFirstGlobal', p, [p]), ('GetNextGlobal', p, [p]),
            ('GetPointerAddressSpace', u, [p]), ('TypeOf', p, [p]), ('IsDeclaration', u, [p]),
            ('GlobalGetValueType', p, [p]), ('GetAlignment', u, [p]), ('ABIAlignmentOfType', u, [p, p]),
            ('ABISizeOfType', c.c_uint64, [p, p])]:
            fn = getattr(self.llvm, 'LLVM' + name)
            fn.restype, fn.argtypes = result, args
            setattr(self, name, fn)

    def decode(self, blob):
        ctx = self.ContextCreate()
        buf = self.CreateMemoryBufferWithMemoryRangeCopy(blob, len(blob), b'air')
        mod, msg = c.c_void_p(), None
        try:
            check(not self.ParseBitcodeInContext2(ctx, buf, c.byref(mod)), 'invalid bitcode')
            msg = self.PrintModuleToString(mod)
            layout = self.GetModuleDataLayout(mod)
            g, total = self.GetFirstGlobal(mod), 0
            while g:
                if self.GetPointerAddressSpace(self.TypeOf(g)) == 3 and not self.IsDeclaration(g):
                    ty = self.GlobalGetValueType(g)
                    align = self.GetAlignment(g) or self.ABIAlignmentOfType(layout, ty)
                    total += (-total % align) + self.ABISizeOfType(layout, ty)
                g = self.GetNextGlobal(g)
            return c.string_at(msg).decode(), total
        finally:
            if msg:
                self.DisposeMessage(msg)
            if mod:
                self.DisposeModule(mod)
            self.DisposeMemoryBuffer(buf)
            self.ContextDispose(ctx)

    def call(self, name, ll, stage):
        out, length, err = c.c_void_p(), c.c_size_t(), c.create_string_buffer(4096)
        try:
            rc = getattr(self.x, name)(ll.encode(), stage.encode(), c.byref(out), c.byref(length), err, len(err))
            if rc or not out:
                raise RuntimeError(err.value.decode(errors='replace'))
            return c.string_at(out, length.value)
        finally:
            if out:
                self.free(out, length)


# AIR metadata tuples have numbered references, independent of their order in the file.
SYMBOL = re.compile(r'@("[^"]+"|[\w.$-]+)')
CONSTANT = re.compile(r'^!\d+ = !\{.*\.MTL_FC_INIT_.*, !"([^"]+)", !"([^"]+)", i32 (\d+), i1 (true|false)\}$', re.M)


def metadata(ll, dynamic=False):
    nodes = dict(re.findall(r'^!([\w.]+) = !\{(.*)\}$', ll, re.M))
    defined, declared, exports = set(), set(), []
    for line in ll.splitlines():
        if not line.startswith(('declare ', 'define ')):
            continue
        sym = SYMBOL.search(line)
        if not sym:
            continue
        name = sym[1].strip('"')
        if name.startswith(('air.', 'llvm.')):
            continue
        if line.startswith('declare '):
            declared.add(name)
        else:
            defined.add(name)
            if not re.search(r' (internal|private|hidden|available_externally) ', line[:sym.start()]):
                exports.append(name)
    visible = []
    for stage in STAGES + ('ci', 'intersection'):
        for ref in re.findall(r'!(\d+)', nodes.get('air.' + stage, '')):
            row = nodes.get(ref, '')
            sym = SYMBOL.search(row)
            if not sym:
                continue
            name = sym[1].strip('"')
            if stage in STAGES[:5]:
                return name, stage, nodes, row, declared, defined
            if name in defined:
                visible.append(name)
    return visible or (exports if dynamic else []), 'visible', nodes, '', declared, defined


def workgroup(ll, nodes, row):
    refs = re.findall(r'!(\d+)', row)
    maximum = 0
    for ref in refs[2:]:
        m = re.match(r'!"air.max_work_group_size", i32 (\d+)', nodes.get(ref, ''))
        if m:
            maximum = int(m[1])
            break
    bad = ('addrspace(3)', '@air.wg.barrier', '@air.simdgroup', '@air.simd_', '@air.quad_', 'imageblock',
           '@air.atomic.local', 'air.visible_function_table', 'air.intersection_function_table')
    if len(refs) < 2 or refs[1] not in nodes or any(x in ll for x in bad):
        return maximum, False
    args = nodes[refs[1]]
    for token in args.split(', ') if args else ():
        arg = nodes.get(token[1:], '')
        if not re.match(r'^[^,]+, !"air\.(buffer|texture|sampler|thread_position_in_grid|threads_per_grid)"', arg) or '!"air.address_space", i32 3' in arg:
            return maximum, False
    return maximum, True


def translate(rt, ll, static, name, stage, nodes, row):
    maximum, grid = workgroup(ll, nodes, row)
    constants = [dict(type=t, name=k, index=int(i), required=r == 'true') for t, k, i, r in CONSTANT.findall(ll)]
    flags = GRID | FC
    if stage in ('mesh', 'object'):
        flags |= MESH
    if stage == 'visible' or any(s in ll for s in ('@air.dyld_lib_table', 'air.intersection_function_table', 'air.visible_function_table')):
        flags |= LINK
    if '!"air.imageblock", !"implicit"' in ll:
        flags |= TILE
    if isinstance(name, str) and (name.startswith('__entry_') or '!"air.constant"' in ll):
        flags |= BYVAL
    spv = refl = b''
    # The plugin's u2 path also retypes byte GEPs before unrolling these modules.
    # Keep their index, but let the runtime apply that transformation before translation.
    if flags == (GRID | FC) and 'air.simdgroup_matrix_8x8' not in ll:
        try:
            spv = rt.call('nvmtl_translate', ll, stage)
            refl = rt.call('nvmtl_reflect', ll, stage)
            flags |= COMPLETE | REFL
        except RuntimeError as error:
            spv = refl = b''
            if re.search('visible|unresolved|undefined|external', str(error), re.I):
                flags |= LINK
            elif 'air.constant' in str(error):
                flags |= BYVAL
            print(f'{name}: deferred: {error}', file=sys.stderr)
    return grid, flags, maximum, static, spv, refl, encode(constants)


def scan(data, rt, cache, entries):
    pos, blobs, decl, defs = 0, [], set(), set()
    while True:
        i = data.find(AIR, pos)
        if i < 0 or i + 20 > len(data):
            break
        pos = i + 1
        off, n = struct.unpack_from('<II', data, i+8)
        if off < 20 or not n or i + off + n > len(data):
            continue
        pos = i + off + n
        check(off + n <= 64 << 20, 'AIR blob exceeds in-process LLVM limit')
        blob = data[i:pos]
        key = sha(blob)
        dynamic = data.startswith(b'MTLB') and data[10] == 2
        if (key, dynamic) not in cache:
            ll, static = rt.decode(blob)
            name, stage, nodes, row, declared, defined = metadata(ll, dynamic)
            sid = STAGES.index(stage) + 1
            if name and (key, sid) not in entries:
                entries[key, sid] = translate(rt, ll, static, name, stage, nodes, row)
            cache[key, dynamic] = name, stage, declared, defined
        name, stage, declared, defined = cache[key, dynamic]
        if name:
            blobs.append([i, name, stage])
            decl.update(declared)
            defs.update(defined)
    check(blobs, 'no indexable AIR entries')
    return dict(v=1, length=len(data), blobs=blobs, externs=sorted(decl - defs))


def atomic_write(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        try:
            tmp.write(data)
            tmp.flush()
            os.fchmod(tmp.fileno(), 0o644)
            tmp.close()
            os.replace(tmp.name, path)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    cmds = parser.add_subparsers(dest='cmd', required=True)
    build = cmds.add_parser('build')
    build.add_argument('--metallib', action='append', type=Path, required=True)
    build.add_argument('--plugin', type=Path, required=True)
    build.add_argument('--output', type=Path, required=True)
    build.add_argument('--mode-suffixes', default='-u2')
    build.add_argument('--nvpc', type=Path)
    build.add_argument('--manifest-out', type=Path)
    for verb in ('verify', 'inspect'):
        sub = cmds.add_parser(verb)
        sub.add_argument('path', type=Path)
        sub.add_argument('--tag')
    # argparse normally treats a separate '-u2' value as another option.
    argv = sys.argv[1:]
    if '--mode-suffixes' in argv:
        i = argv.index('--mode-suffixes')
        if i + 1 < len(argv) and not argv[i+1].startswith('--'):
            argv[i:i+2] = ['--mode-suffixes=' + argv[i+1]]
    args = parser.parse_args(argv)
    if args.cmd == 'build':
        rt = Runtime(args.plugin)
        tag = 'sha256-' + sha((args.plugin / 'Contents/MacOS/libnvmtl_translate.dylib').read_bytes()).hex() + args.mode_suffixes
        libs, entries, cache = {}, {}, {}
        for src in args.metallib:
            for path in sorted(src.rglob('*.metallib')) if src.is_dir() else [src]:
                data = path.read_bytes()
                key = sha(data)
                if key not in libs:
                    libs[key] = scan(data, rt, cache, entries)
        check(libs, 'no input libraries')
        pack = archive(libs, entries, tag, sha(args.nvpc.read_bytes()) if args.nvpc else bytes(32))
        summary = verify(pack, tag)
        atomic_write(args.output, pack)
        if args.manifest_out:
            atomic_write(args.manifest_out, encode(dict(summary, spvpack_sha256=sha(pack).hex())) + b'\n')
    else:
        check(args.path.stat().st_size <= LIMIT, 'pack exceeds 256 MiB')
        summary = verify(args.path.read_bytes(), args.tag)
    print(json.dumps(summary, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, AttributeError, struct.error) as exc:
        sys.exit(f'spvpack: {exc}')
