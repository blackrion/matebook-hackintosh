# SPDX-License-Identifier: MIT
"""Reconstruct Annex B from actual INSERT payloads plus independent PCM bodies."""
from pathlib import Path
import struct
import sys

root = Path(sys.argv[1])
packets = (root/'encode.bin').read_bytes()
offset = 0
for name, fixed, words, sizes in (
        ('frame.264', 71, 84, (80, 64, 52)),
        ('frame.265', 95, 122, (192, 232, 88, 56)),
        ('main10.265', 95, 122, (192, 232, 88, 56))):
    pos = offset + fixed*4
    header = bytearray()
    for i, expected in enumerate(sizes):
        op, flags = struct.unpack_from('<II', packets, pos)
        pos += 8
        n = op & 4095
        bits = (n-1)*32 + ((flags >> 8) & 63)
        skip = (flags >> 4) & 15
        last = i == len(sizes)-1
        if bits != expected or not flags & 8 or bool(flags & 4) != last:
            sys.exit(f'{name} invalid INSERT {i}')
        data = packets[pos:pos+(bits+7)//8]
        pos += n*4
        header.extend(data[:skip])
        for b in data[skip:]:
            if b <= 3 and header[-2:] == bytes(2):
                header.append(3)
            header.append(b)
    offset += words*4
    ref = (root/name).read_bytes()
    if bits % 8:  # AVC I_PCM mb_type starts in the low nibble.
        header[-1] |= ref[len(header)-1] & ((1 << (8-bits%8))-1)
    result = header + ref[len(header):]
    if pos != offset or result != ref:
        sys.exit(f'{name} reference mismatch')
    (root/('pak-'+name)).write_bytes(result)
    print(f'{name} PAK {words}/{words} DWORD, {len(result)} bytes identical')
if len(packets) != offset:
    sys.exit('unexpected trailing packets')
