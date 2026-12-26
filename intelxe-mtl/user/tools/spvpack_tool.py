#!/usr/bin/env python3
"""Build SPVPACK1 from trusted AIR inputs, or inspect an archive without loading a plugin."""
import argparse
from collections import Counter
import ctypes as c
import hashlib
from itertools import islice
import json
import os
from pathlib import Path
import re
import stat
import struct
import sys
import tempfile

HEADER = struct.Struct('<8sIIQIIQQQ160s32s32s')
LIB = struct.Struct('<32sQQII')
ENTRY = struct.Struct('<32sBBHIIIQIIQIIQII')
LIMIT = 256 << 20
MAX_LIBRARY = 512 << 20
MAX_AIR = 64 << 20
MAX_RESULT = 32 << 20
MAX_ARGUMENT_METADATA = 64 << 10
SYSTEM_LIBRARY = Path('/System/Library')
# Locked baseline. CoreAnimation ships its desktop shaders in QuartzCore.
DESKTOP = (
    'Frameworks/CoreDisplay.framework/Resources/default.metallib',
    'Frameworks/QuartzCore.framework/Resources/default.metallib',
    'PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib',
    'PrivateFrameworks/CoreUI.framework/Resources/default.metallib',
    'Frameworks/CoreImage.framework/CoreImage.metallib',
    'Frameworks/CoreImage.framework/Resources/default.metallib',
    'Frameworks/Metal.framework/Resources/default.metallib',
    'Frameworks/Metal.framework/Resources/MTLECBE.metallib',
)
DESKTOP_TREES = (
    *(f'Frameworks/{name}.framework' for name in (
        'CoreAnimation', 'CoreDisplay', 'QuartzCore', 'CoreImage', 'ImageIO', 'Metal', 'MetalFX',
        'WebKit', 'WebCore', 'WebGPU', 'MetalPerformanceShaders', 'MetalPerformanceShadersGraph',
        'Vision', 'VideoToolbox', 'CoreMedia', 'CoreMediaIO', 'CoreVideo', 'MediaToolbox')),
    *(f'PrivateFrameworks/{name}.framework' for name in (
        'CoreUI', 'SkyLight', 'WebCore', 'CoreAnimation', 'VisionCore', 'CoreComposite',
        'IconRendering', 'RenderBox', 'VideoProcessing')),
    'CoreServices/Finder.app',
)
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


def read_bounded(path, limit):
    # Check the opened file and a trailing byte so a growth race cannot
    # turn the size check into an unbounded read.
    check(path.is_file(), f'not a regular file: {path}')
    with path.open('rb') as src:
        sb = os.fstat(src.fileno())
        check(stat.S_ISREG(sb.st_mode) and 0 < sb.st_size <= limit, f'invalid size: {path}')
        data = src.read(sb.st_size + 1)
        check(len(data) == sb.st_size, f'size changed: {path}')
        return data


def corpus(preset, sources, root=SYSTEM_LIBRARY):
    """Return canonical inputs and the optional framework coverage for this OS."""
    root = root.resolve()
    paths, absent, archives = set(), [], []
    roots = {root}
    if root == SYSTEM_LIBRARY:
        # Tahoe's WebKit.framework is mounted from the OS Cryptex.
        roots.add(Path('/System/Cryptexes/OS/System/Library').resolve())

    def include(path):
        canonical = path.resolve(strict=True)
        check(roots.intersection(canonical.parents), f'preset input escapes system library: {path}')
        paths.add(canonical)

    if preset:
        check(preset in ('desktop', 'desktop-full'), 'unknown preset')
        for rel in DESKTOP:
            path = root / rel
            if path.is_file():
                include(path)
            else:
                absent.append(rel)
    if preset == 'desktop-full':
        for rel in DESKTOP_TREES:
            tree = root / rel
            if tree.is_dir():
                check(roots.intersection(tree.resolve().parents), f'preset tree escapes system library: {tree}')
            found = False
            for path in sorted(tree.rglob('*.metallib')) if tree.is_dir() else ():
                # Binary archives hold many compiled variants under the same
                # names. They are not MTLLibrary entry-point dictionaries.
                if path.name.endswith(('_bin.metallib', '.binary.metallib')) or path.name in ('archive.metallib', 'binary.metallib'):
                    archives.append(path.relative_to(root).as_posix())
                    continue
                if path.is_file():
                    include(path)
                    found = True
            if not found:
                absent.append(rel)
    explicit = set()
    for src in sources:
        files = sorted(src.rglob('*.metallib')) if src.is_dir() else [src]
        check(files, f'no metallibs: {src}')
        for path in files:
            check(path.is_file(), f'not a regular file: {path}')
            explicit.add(path.resolve(strict=True))
    paths.update(explicit)
    check(paths, 'no input libraries: supply --metallib or an installed --preset')
    return sorted(paths), explicit, dict(missing=sorted(absent), binary_archives=sorted(archives))


def archive(libs, entries, tag, nvpc=bytes(32)):
    tag = tag.encode('ascii')
    check(0 < len(tag) < 160 and b'\0' not in tag, 'invalid tag')
    eo = HEADER.size + len(libs) * LIB.size
    po = eo + len(entries) * ENTRY.size
    check(libs and entries and po <= LIMIT and len(nvpc) == 32, 'invalid archive tables')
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
        check(len(key) == 32 and 0 < rec['length'] <= MAX_LIBRARY, 'invalid library identity')
        tables.extend(LIB.pack(key, rec['length'], *add(encode(rec))))
    for (key, stage), (grid, flags, maximum, static, spv, refl, fc) in sorted(entries.items()):
        check(len(key) == 32 and 1 <= stage <= len(STAGES) and 0 <= maximum < 2**32 and
              0 <= static < 2**32, 'invalid entry fields')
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
    check(tag and b'\0' in raw and not any(raw[len(tag):]) and (expected_tag is None or tag == expected_tag), 'invalid tag')
    check(nl and ne and not ((lo | eo) & 7) and HEADER.size <= lo and lo + nl * LIB.size <= eo and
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
        check(isinstance(rec, dict) and rec.get('v') == 1 and 0 < length <= MAX_LIBRARY and rec.get('length') == length
              and isinstance(rec.get('blobs'), list) and rec['blobs'] and isinstance(rec.get('externs'), list)
              and all(isinstance(x, str) for x in rec['externs']), 'invalid library index')
        for blob in rec['blobs']:
            check(isinstance(blob, list) and len(blob) == 3, 'invalid blob record')
            pos, name, stage = blob
            check(type(pos) is int and 0 <= pos <= length - 20 and stage in STAGES and name and
                  (isinstance(name, str) if stage != 'visible' else isinstance(name, list) and
                   all(isinstance(s, str) and s for s in name)), 'invalid blob')
        arguments = rec.get('arg_meta', {})
        check(isinstance(arguments, dict), 'invalid argument metadata')
        stages = {name: stage for _, name, stage in rec['blobs'] if isinstance(name, str)}
        for name, text in arguments.items():
            check(name in stages and isinstance(text, str) and len(text.encode()) <= MAX_ARGUMENT_METADATA,
                  'invalid argument metadata')
            entry, stage, nodes, row, *_ = metadata(text)
            check((entry, stage) == (name, stages[name]) and text == argument_metadata(name, stage, nodes, row),
                  'incomplete argument metadata')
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
                  and isinstance(r.get('type'), str) and type(r.get('index')) is int and 0 <= r['index'] < 2**32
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
        check(20 <= len(blob) <= MAX_AIR and blob.startswith(AIR), 'invalid AIR container')
        off, size = struct.unpack_from('<II', blob, 8)
        check(20 <= off <= len(blob) - 4 and size == len(blob) - off and
              blob[off:off+4] == b'BC\xc0\xde', 'invalid AIR bitcode range')
        ctx = self.ContextCreate()
        check(ctx, 'LLVM context allocation failed')
        buf, mod, msg = None, c.c_void_p(), None
        try:
            buf = self.CreateMemoryBufferWithMemoryRangeCopy(blob, len(blob), b'air')
            check(buf and not self.ParseBitcodeInContext2(ctx, buf, c.byref(mod)) and mod, 'invalid bitcode')
            msg = self.PrintModuleToString(mod)
            layout = self.GetModuleDataLayout(mod)
            check(msg and layout, 'invalid LLVM module')
            g, total = self.GetFirstGlobal(mod), 0
            while g:
                if self.GetPointerAddressSpace(self.TypeOf(g)) == 3 and not self.IsDeclaration(g):
                    ty = self.GlobalGetValueType(g)
                    align = self.GetAlignment(g) or self.ABIAlignmentOfType(layout, ty)
                    check(align and not (align & (align - 1)), 'invalid threadgroup alignment')
                    total += (-total % align) + self.ABISizeOfType(layout, ty)
                    check(total < 2**32, 'threadgroup storage exceeds SPVPACK1')
                g = self.GetNextGlobal(g)
            return c.string_at(msg).decode(), total
        finally:
            if msg:
                self.DisposeMessage(msg)
            if mod:
                self.DisposeModule(mod)
            if buf:
                self.DisposeMemoryBuffer(buf)
            self.ContextDispose(ctx)

    def call(self, name, ll, stage):
        out, length, err = c.c_void_p(), c.c_size_t(), c.create_string_buffer(4096)
        try:
            rc = getattr(self.x, name)(ll.encode(), stage.encode(), c.byref(out), c.byref(length), err, len(err))
            if rc or not out:
                raise RuntimeError(err.value.decode(errors='replace'))
            check(0 < length.value <= MAX_RESULT, f'invalid {name} output size')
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


def argument_metadata(name, stage, nodes, row):
    """Preserve the entry's numbered tuples for the plugin's AIR argument parser."""
    if stage not in STAGES[:3] or not isinstance(name, str) or f'@{name}, ' not in row:
        return None
    root = 'air.' + stage
    entry = next((ref for ref in re.findall(r'!(\d+)', nodes.get(root, '')) if nodes.get(ref) == row), None)
    if entry is None or len(re.findall(r'!(\d+)', row)) < 2:
        return None
    # Include the full reachable type graph, including nested struct members.
    # An incomplete or oversized graph must fall back to the original AIR.
    lines, stack, seen = [f'!{root} = !{{!{entry}}}\n'], [entry], set()
    size = len(lines[0])
    while stack:
        ref = stack.pop()
        if ref in seen:
            continue
        if ref not in nodes or len(ref) > 10 or int(ref) > 0x7fffffff or len(seen) >= 256:
            return None
        seen.add(ref)
        line = f'!{ref} = !{{{nodes[ref]}}}\n'
        size += len(line.encode())
        if size > MAX_ARGUMENT_METADATA:
            return None
        lines.append(line)
        stack.extend(reversed(re.findall(r'!(\d+)', nodes[ref])))
    return ''.join(lines)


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


def translate(rt, ll, static, name, stage, nodes, row, reasons=None):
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
    reason = next((label for bit, label in ((MESH, 'mesh_object'), (LINK, 'link'),
                  (TILE, 'implicit_tile'), (BYVAL, 'by_value')) if flags & bit), None)
    if not reason and 'air.simdgroup_matrix_8x8' in ll:
        reason = 'matrix_unroll'
    if not reason:
        try:
            spv = rt.call('nvmtl_translate', ll, stage)
            refl = rt.call('nvmtl_reflect', ll, stage)
            flags |= COMPLETE | REFL
        except RuntimeError as error:
            reason = 'reflection' if spv else 'translation'
            spv = refl = b''
            if re.search('visible|unresolved|undefined|external', str(error), re.I):
                flags |= LINK
                reason = 'link'
            elif 'air.constant' in str(error):
                flags |= BYVAL
                reason = 'by_value'
            elif 'imageblock' in str(error):
                reason = 'imageblock'
            if reasons is None:
                print(f'{name}: deferred: {error}', file=sys.stderr)
    if reason and reasons is not None:
        reasons.append(reason)
    return grid, flags, maximum, static, spv, refl, encode(constants)


def scan(data, rt, cache, entries, audit=None, pack_args=False):
    check(0 < len(data) <= MAX_LIBRARY, 'invalid metallib size')
    dynamic = data.startswith(b'MTLB') and len(data) > 10 and data[10] == 2
    pos, blobs, decl, defs = 0, [], set(), set()
    arguments = {}
    while True:
        i = data.find(AIR, pos)
        if i < 0:
            break
        check(i <= len(data) - 20, 'truncated AIR header')
        off, n = struct.unpack_from('<II', data, i+8)
        check(off >= 20 and n and off + n <= len(data) - i, 'invalid AIR range')
        pos = i + off + n
        check(off + n <= MAX_AIR, 'AIR blob exceeds in-process LLVM limit')
        blob = data[i:pos]
        key = sha(blob)
        if (key, dynamic, pack_args) not in cache:
            ll, static = rt.decode(blob)
            name, stage, nodes, row, declared, defined = metadata(ll, dynamic)
            sid = STAGES.index(stage) + 1
            if name and (key, sid) not in entries:
                reasons = [] if audit is not None else None
                entries[key, sid] = translate(rt, ll, static, name, stage, nodes, row, reasons)
                if reasons:
                    audit.append(dict(air_sha256=key.hex(), stage=stage, name=name, reason=reasons[0]))
            args = (argument_metadata(name, stage, nodes, row)
                    if pack_args and name and entries[key, sid][1] & COMPLETE else None)
            cache[key, dynamic, pack_args] = name, stage, declared, defined, args
        name, stage, declared, defined, args = cache[key, dynamic, pack_args]
        if name:
            blobs.append([i, name, stage])
            if args:
                arguments[name] = args
            elif isinstance(name, str):
                arguments.pop(name, None)
            decl.update(declared)
            defs.update(defined)
    if not blobs:
        raise NoEntries('no indexable AIR entries')
    rec = dict(v=1, length=len(data), blobs=blobs, externs=sorted(decl - defs))
    if arguments:
        rec['arg_meta'] = arguments
    return rec


class NoEntries(ValueError):
    """A framework can ship a binary-only library that cannot be translated."""


def build_inputs(rt, paths, explicit, audit, pack_args=False):
    libs, entries, cache = {}, {}, {}
    deferred, inputs, skipped = [], [], []
    used = HEADER.size
    for path in paths:
        data = read_bounded(path, MAX_LIBRARY)
        key = sha(data)
        if key in libs:
            continue
        first, before = len(entries), len(deferred)
        try:
            rec = scan(data, rt, cache, entries, deferred if audit is not None else None, pack_args)
        except NoEntries:
            if path in explicit:
                raise
            skipped.append(str(path))
            continue
        except ValueError as exc:
            raise ValueError(f'{path}: {exc}') from exc
        libs[key] = rec
        for item in deferred[before:]:
            item['library_sha256'] = key.hex()
        inputs.append(dict(path=str(path), sha256=key.hex(), bytes=len(data), blobs=len(rec['blobs']),
                           argument_metadata=len(rec.get('arg_meta', {}))))
        # Reject oversized corpora before copying the payloads into the archive.
        used += LIB.size + len(encode(rec))
        for entry in islice(entries.values(), first, None):
            used += ENTRY.size + sum(len(part) for part in entry[4:])
        check(used <= LIMIT, f'pack exceeds 256 MiB at {path}')
    check(libs, 'no indexable input libraries')
    if audit is not None:
        audit.update(inputs=inputs, no_entries=skipped, deferred=deferred,
                     deferred_reasons=dict(Counter(item['reason'] for item in deferred)))
    return libs, entries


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
    build.add_argument('--metallib', action='append', type=Path, default=[],
                       help='Explicit input file or tree, can be combined with a preset')
    build.add_argument('--preset', choices=('desktop', 'desktop-full'),
                       help='Eight desktop libraries, or include desktop, media, MPS and Vision frameworks')
    build.add_argument('--system-library', type=Path, default=SYSTEM_LIBRARY,
                       help='System/Library root for presets (default: /System/Library)')
    build.add_argument('--plugin', type=Path, required=True)
    build.add_argument('--output', type=Path, required=True)
    build.add_argument('--mode-suffixes', default='-u2')
    build.add_argument('--nvpc', type=Path)
    build.add_argument('--manifest-out', type=Path)
    build.add_argument('--report-out', type=Path, help='JSON input identities, missing frameworks and deferred reasons')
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
        paths, explicit, audit = corpus(args.preset, args.metallib, args.system_library)
        outputs = [p.resolve() for p in (args.output, args.manifest_out, args.report_out) if p]
        translator = args.plugin / 'Contents/MacOS/libnvmtl_translate.dylib'
        protected = set(paths) | {translator.resolve(), (args.plugin / 'Contents/MacOS/air-runtime/libLLVM.dylib').resolve()}
        if args.nvpc:
            protected.add(args.nvpc.resolve())
        check(len(set(outputs)) == len(outputs) and not protected.intersection(outputs), 'output paths overlap')
        rt = Runtime(args.plugin)
        tag = 'sha256-' + sha(read_bounded(translator, MAX_LIBRARY)).hex() + args.mode_suffixes
        libs, entries = build_inputs(rt, paths, explicit, audit if args.preset or args.report_out else None,
                                     pack_args=args.preset == 'desktop-full')
        pack = archive(libs, entries, tag, sha(read_bounded(args.nvpc, MAX_LIBRARY)) if args.nvpc else bytes(32))
        summary = verify(pack, tag)
        atomic_write(args.output, pack)
        manifest = dict(summary, spvpack_sha256=sha(pack).hex())
        if args.manifest_out:
            atomic_write(args.manifest_out, encode(manifest) + b'\n')
        if args.report_out:
            atomic_write(args.report_out, encode(dict(audit, preset=args.preset, **manifest)) + b'\n')
        if args.preset:
            summary.update(preset=args.preset, deferred_reasons=audit['deferred_reasons'],
                           missing=audit['missing'], skipped=len(audit['binary_archives']) + len(audit['no_entries']))
    else:
        summary = verify(read_bounded(args.path, LIMIT), args.tag)
    print(json.dumps(summary, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, AttributeError, struct.error) as exc:
        sys.exit(f'spvpack: {exc}')
