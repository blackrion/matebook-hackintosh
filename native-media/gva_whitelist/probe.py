# SPDX-License-Identifier: MIT
"""Read only the x86_64 AppleGVA __TEXT extracted from 25G342. Never dlopen."""
import hashlib
import struct
import subprocess
import sys
from pathlib import Path

image = Path(sys.argv[1])
uuid = "CC4FCC4C-C670-3359-A682-BCBAEA945214"
if uuid not in subprocess.check_output(["dwarfdump", "--uuid", image], text=True):
    sys.exit("Unsupported AppleGVA UUID")
data = image.read_bytes()
# VM address = 0x7ffa0c000000 + suffix. __TEXT fileoff is zero.
origin = 0x57c000
regions = [
    (0x59f631, 0x59f710, "41d0d744f8c048000ef2773709491db2b26d23848d8f1d02756e1f87cdfddb73"),
    (0x59f844, 0x59f916, "e0872ef631cd58e2b8bf7909ba7d7bb910c39b3e34fa39bdfbe5944c0d1a41ac"),
    (0x59f9dd, 0x59fb3c, "5704d812196410ad9e1d21d7acce388ffe1a0f561a77923d08def3ae787cb061"),
    (0x5c98da, 0x5c9a24, "6883600df77b1584238a9269be1db5df20d04c533d0b04b2d3c8ac5093d17785"),
    (0x5c9a24, 0x5c9b24, "edbb7e2c54b52d11fc771255493ace374bbae17efd3402951bf1013a3b3d08d1"),
]
for start, end, digest in regions:
    if hashlib.sha256(data[start-origin:end-origin]).hexdigest() != digest:
        sys.exit(f"Unexpected branch bytes at {start:x}")


def word(pc, fmt="I"):
    return struct.unpack_from("<" + fmt, data, pc - origin)[0]


def gate(ati, nv, intel, extra):
    result = {word(extra)}
    for base, mask in [(0x1020000, word(ati)), (0x1040002, word(nv)),
                       (0x1080000, word(intel, "Q"))]:
        result.update(base + bit for bit in range(mask.bit_length()) if mask >> bit & 1)
    return result


connect = gate(0x59f6bc, 0x59f69d, 0x59f64c, 0x59f65c)
create = gate(0x59f8c1, 0x59f8b2, 0x59f860, 0x59f86f)
if connect != create or len(create) != 14 or create & {0x7d55, 0x1080040, 0x1087d55}:
    sys.exit("Unexpected gate set")


def target(table, index):
    return table + word(table + 4 * index, "i")


def diagnostic(pc):
    # RIP-relative lea of the online/diagnostic C string.
    offset = pc + 7 + word(pc + 3, "i") - origin
    return data[offset:data.index(b"\0", offset)].decode("ascii")


def mapping(rid):
    if rid < 0x1040000:
        return diagnostic(0x59fa9c), 3, 1 if rid == 0x1020000 else 2
    if rid < 0x1080000:
        if rid == 0x1040008:
            return diagnostic(0x59faad), 2, "SubID 1..3 -> 2..4, else 0"
        return "N/A", 2, 1
    i = rid - 0x1080000
    if i <= 8:
        label = diagnostic(target(0x59fb18, i) + 14)
        branch = target(0x5c9a00, i)
        return label, 4, (1 if branch == 0x5c99eb else
                          word(branch + (6 if branch == 0x5c99d3 else 1)))
    return {16: (diagnostic(0x59fa50), 4, word(0x5c99e0)), 32: (diagnostic(0x59fa67), 4, word(0x5c99e7)),
            128: (diagnostic(0x59fa07), 4, word(0x5c998a))}[i]


print(uuid, "PluginConnect == Create, renderer / diagnostic / +4 / +8")
for renderer in sorted(create):
    print(f"{renderer:08x}", *mapping(renderer))
print("capability array +0x18, count +0x10, kinds",
      *(hex(word(pc)) for pc in (0x5c9a5b, 0x5c9a95, 0x5c9ad2, 0x5c9adb)))
