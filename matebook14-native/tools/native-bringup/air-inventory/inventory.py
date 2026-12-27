#!/usr/bin/env python3
"""Read-only desktop metallib inventory. Counts static sites, never executes AIR."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import struct
import sys

CHAR6 = b'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._'
BC = b'BC\xc0\xde'


class Bits:
    """LLVM little-endian bitstream, including BLOCKINFO abbreviations."""
    def __init__(self, data):
        self.data = data
        self.pos = 0
        self.shared = defaultdict(list)

    def read(self, n):
        p = self.pos
        self.pos += n
        if n > 64 or self.pos > len(self.data)*8:
            raise ValueError('bad bit range')
        return (int.from_bytes(self.data[p//8:p//8+9], 'little') >> (p % 8)) & ((1 << n)-1)

    def vbr(self, n):
        if n < 2:
            raise ValueError('bad VBR')
        v = shift = 0
        high = 1 << (n-1)
        while shift <= 64:
            x = self.read(n)
            v |= (x & (high-1)) << shift
            if x < high:
                return v
            shift += n-1
        raise ValueError('VBR overflow')

    def operand(self):
        if self.read(1):
            return (0, self.vbr(8))
        k = self.read(3)
        return k, self.vbr(5) if k in (1, 2) else 0

    def scalar(self, k, n):
        if k == 0:
            return n
        if k == 1:
            return self.read(n)
        if k == 2:
            return self.vbr(n)
        if k == 4:
            return CHAR6[self.read(6)]
        raise ValueError('bad encoding')

    def block(self, bid, width, end, depth=0):
        if depth > 32 or width < 2 or end > len(self.data)*8:
            raise ValueError('invalid block')
        abbrevs = self.shared[bid].copy()
        dest = abbrevs
        while self.pos < end:
            code = self.read(width)
            if code == 0:
                self.pos = (self.pos+31) & ~31
                if self.pos != end:
                    raise ValueError('invalid end')
                return
            if code == 1:
                child, size = self.vbr(8), self.vbr(4)
                self.pos = (self.pos+31) & ~31
                stop = self.read(32)*32 + self.pos
                if stop > end:
                    raise ValueError('oversized child')
                yield child, -1, [], None
                yield from self.block(child, size, stop, depth+1)
                yield child, -2, [], None
                continue
            if code == 2:
                dest.append([self.operand() for _ in range(self.vbr(5))])
                continue
            blob = None
            if code == 3:
                tag = self.vbr(6)
                values = [self.vbr(6) for _ in range(self.vbr(6))]
            else:
                values = []
                ops = iter(abbrevs[code-4])
                for k, n in ops:
                    if k == 3:
                        item = next(ops, None)
                        count = self.vbr(6)
                        if not item or count > end:
                            raise ValueError('bad array')
                        values.extend(self.scalar(*item) for _ in range(count))
                    elif k == 5:
                        count = self.vbr(6)
                        start = ((self.pos+31) & ~31)//8
                        self.pos = (start + count + 3)//4*32
                        blob = self.data[start:start+count]
                    else:
                        values.append(self.scalar(k, n))
                tag = values.pop(0)
            if self.pos > end:
                raise ValueError('record overrun')
            if bid == 0 and tag == 1:
                dest = self.shared[values[0]]
            yield bid, tag, values, blob

    def records(self):
        if self.data[:4] != BC:
            raise ValueError('missing LLVM magic')
        self.pos = 32
        return self.block(-1, 2, len(self.data)*8)


def string(v):
    return bytes(v).decode('utf8', 'replace')


def metadata(v, blob):
    lengths = Bits(blob[:v[1]])
    pos = v[1]
    for _ in range(v[0]):
        n = lengths.vbr(6)
        yield string(blob[pos:pos+n])
        pos += n


def attributes(v):
    # PARAMATTR_GRP_ENTRY: group ID, index, then enum/int/string pairs.
    if v[1] in (0, 0xffffffff):
        return
    i = 2
    while i < len(v):
        kind = v[i]
        i += 1
        if kind in (0, 1, 5, 6):
            yield 'enum.' + str(v[i])
            i += 1 + (kind in (1, 6))
        elif kind in (3, 4):
            j = v.index(0, i)
            yield string(v[i:j])
            i = j+1 if kind == 3 else v.index(0, j+1)+1
        else:
            yield 'unparsed-kind.' + str(kind)
            break


FEATURES = {
    'texture': ('air.texture', 'air.ci_texture', '_texture_', '.texture_'),
    'sampler': ('air.sampler', 'air.ci_sampler', 'air.sample_texture'),
    'threadgroup_memory': ('air.threadgroup_memory', 'air.threadgroup_buffer'),
    'imageblock': ('imageblock',),
    'argument_buffer': ('argument_buffer', 'indirect_buffer'),
    'function_constants': ('function_constant', 'function.constant'),
    'atomic': ('air.atomic',),
    'simdgroup': ('simdgroup', 'air.simd_', 'air.simd.'),
}


def analyse(data):
    out = defaultdict(Counter)
    types, bodies, names, calls = [], [], {}, Counter()
    table = b''
    next_id = 0
    body = 0
    flags = set()
    # LLVM v2: module values precede local arguments, constants and SSA results.
    for b, c, v, blob in Bits(data).records():
        if b == 8:
            if c == 1 and v != [2]:
                raise ValueError('requires MODULE_VERSION 2')
            if c == 2:
                out['targets'][string(v)] += 1
            if c in (7, 8, 9, 14, 18):
                if c == 8:
                    names[next_id] = v[:2]
                    if not v[4]:
                        bodies.append(v[2])
                next_id += 1
        elif b == 17 and c > 1 and c != 19:
            types.append((c, v))
            if c in (8, 25) and v[-1] == 3:
                flags.add('threadgroup_memory')
        elif b == 10 and c == 3:
            out['parameter_attributes'].update(attributes(v))
        elif b == 11 and c > 1:
            next_id += 1
        elif b == 15 and c in (1, 4, 35):
            items = metadata(v, blob) if c == 35 else [string(v)]
            out['metadata'].update(s for s in items if s.startswith('air.'))
        elif b == 23 and c == 1:
            table = blob
        elif b == 12:
            if c == -1:
                base = next_id
                next_id += len(types[bodies[body]][1])-2
                body += 1
            elif c == -2:
                next_id = base
            elif c not in (1, 33, 35, 55):
                out['opcodes'][str(c)] += 1
                if c in (37, 38, 41, 42, 45, 46, 59):
                    flags.add('atomic')
                if c == 34:
                    index = 2 + bool(v[1] & (1 << 17))
                    if not v[1] & (1 << 15):
                        raise ValueError('implicit call type')
                    calls[next_id-v[index+1]] += 1
                    if types[types[v[index]][1][1]][0] == 2:
                        continue
                if c not in (10, 11, 12, 15, 24, 31, 36, 39, 42, 44, 45, 48, 49):
                    next_id += 1
    for ident, count in calls.items():
        if ident not in names:
            out['call_resolution']['unresolved'] += count
            continue
        start, n = names[ident]
        name = string(table[start:start+n])
        if name.startswith('air.'):
            out['builtins'][name] += count
        out['call_resolution']['air' if name.startswith('air.') else 'other'] += count
    keys = '\n'.join([*out['metadata'], *out['builtins']])
    for feature, markers in FEATURES.items():
        if any(m in keys for m in markers):
            flags.add(feature)
    out['features'].update(flags)
    if sum(out['call_resolution'].values()) != out['opcodes']['34']:
        raise ValueError('inconsistent call count')
    return out


def libraries(d):
    if d[:4] == b'\xca\xfe\xba\xbe':
        for index in range(struct.unpack_from('>I', d, 4)[0]):
            cpu, sub, off, length, _ = struct.unpack_from('>5I', d, 8+20*index)
            if off+length > len(d):
                raise ValueError('truncated fat slice')
            yield f'{cpu:x}:{sub}', off, off+length
    else:
        yield 'thin', 0, len(d)


def entries(d, pos, stop):
    count, = struct.unpack_from('<I', d, pos)
    pos += 4
    for _ in range(count):
        end = pos + struct.unpack_from('<I', d, pos)[0]
        if end > stop or end < pos+8 or d[end-4:end] != b'ENDT':
            raise ValueError('bad function bounds')
        pos += 4
        tags = {}
        while pos < end-4:
            tag, n = struct.unpack_from('<4sH', d, pos)
            pos += 6
            tags[tag] = d[pos:pos+n]
            pos += n
        if pos != end-4:
            raise ValueError('invalid tag length')
        yield tags
        pos = end


STAGES = {0: 'vertex', 1: 'fragment', 2: 'kernel', 4: 'visible', 6: 'mesh', 7: 'object'}


def merge(dest, src):
    for key, values in src.items():
        dest[key].update(values)


def scan(path):
    stats = defaultdict(Counter)
    errors = Counter()
    result = dict(path=str(path), stats=stats, errors=errors)
    seen, modules = set(), set()
    try:
        d = path.read_bytes()
        result['sha256'] = hashlib.sha256(d).hexdigest()
        for label, begin, end in libraries(d):
            pos = begin
            found = 0
            while True:
                i = d.find(b'MTLB', pos, end)
                if i < 0 or i+88 > end:
                    break
                pos = i+4
                major, minor = struct.unpack_from('<HH', d, i+6)
                length, offset, size, _, _, _, _, boff, bsize = struct.unpack_from('<9Q', d, i+16)
                if not (major == 2 and offset == 88 and i+length <= end and
                        offset+size <= length and boff+bsize <= length):
                    continue
                pos = i+length
                found += 1
                digest = hashlib.sha256(memoryview(d)[i:pos]).digest()
                if digest in seen:
                    continue
                seen.add(digest)
                stats['headers'][f'{major}.{minor}'] += 1
                for tags in entries(d, i+offset, i+boff):
                    kind = tags[b'TYPE'][0]
                    stage = STAGES.get(kind, f'type_{kind}')
                    stats['stages'][stage] += 1
                    stats['direct_stages' if i == begin else 'embedded_stages'][stage] += 1
                    a, b, _, _ = struct.unpack('<4H', tags[b'VERS'])
                    stats['versions'][f'{a}.{b}'] += 1
                # Linked libraries may have hundreds of exports per module.
                p = i+boff
                while True:
                    p = d.find(BC, p, i+boff+bsize)
                    if p < 0:
                        break
                    if d[p-20:p-16] != b'\xde\xc0\x17\x0b':
                        raise ValueError('unexpected bitcode wrapper')
                    n = struct.unpack_from('<I', d, p-8)[0]
                    if p+n > i+boff+bsize or n < 4:
                        raise ValueError('bad bitcode size')
                    data = d[p:p+n]
                    p += n
                    key = hashlib.sha256(data).digest()
                    if key in modules:
                        continue
                    modules.add(key)
                    try:
                        merge(stats, analyse(data))
                    except (ValueError, IndexError, TypeError) as exc:
                        errors[str(exc)] += 1
            result.setdefault('slices', {})[label] = found
        if not seen:
            errors['no supported MTLB'] += 1
        result['unique_modules'] = len(modules)
        if not modules:
            errors['no AIR bitcode'] += 1
    except (OSError, ValueError, struct.error, KeyError, IndexError) as exc:
        errors[str(exc)] += 1
    return result


def main():
    import concurrent.futures
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paths', nargs='*', type=Path)
    parser.add_argument('-j', type=int, default=4)
    args = parser.parse_args()
    roots = args.paths or [Path('/System/Library') / folder / (name+'.framework')
                           for folder in ('Frameworks', 'PrivateFrameworks')
                           for name in ('QuartzCore', 'CoreImage', 'CoreUI', 'SkyLight',
                                        'WebKit', 'MetalPerformanceShaders')]
    paths = sorted({p.resolve() for r in roots for p in
                    ([r] if r.is_file() else r.rglob('*.metallib')) if p.is_file()})
    total = defaultdict(Counter)
    with concurrent.futures.ProcessPoolExecutor(args.j) as pool:
        files = list(pool.map(scan, paths))
    for f in files:
        merge(total, f['stats'])
    def top(stats):
        return sorted(stats['builtins'].items(), key=lambda item: (-item[1], item[0]))[:20]

    for f in files:
        f['top20'] = top(f['stats'])
    report = dict(files=files, total=total, top20=top(total),
                  empty_roots=[str(root) for root in roots if root.is_dir() and
                               not any(root.resolve() in p.parents for p in paths)])
    print(json.dumps(report, sort_keys=True, indent=2))
    return int(not paths or any(f['errors'] for f in files))


if __name__ == '__main__':
    sys.exit(main())
