# SPDX-License-Identifier: MIT
"""Read x86_64 AppleGVA and VideoToolbox extracted from 25G342. Never dlopen."""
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


# Pin the reviewed instructions, excluding the extractor's rewritten load commands.
vt_image = Path(sys.argv[2])
vt_uuid = "4D2D150C-A1D1-32EC-A6A8-13644471BE15"
if vt_uuid not in subprocess.check_output(["dwarfdump", "--uuid", vt_image], text=True):
    sys.exit("Unsupported VideoToolbox UUID")
vt = vt_image.read_bytes()
for buf, size, digest in [
    (data, 962560, "562be56335f4d1772d048da038f1b9597a7589c1e9b7c42f6cd5878ae211f398"),
    (vt, 6770688, "aa32aa0714508f0dbddd2633fcc579d075510e289cb1a10d66236b8f82bb6af1"),
]:
    if hashlib.sha256(buf[4096:size]).hexdigest() != digest:
        sys.exit("Unreviewed text image")


def check_call(pc, dest):
    if word(pc, "B") != 0xe8 or pc + 5 + word(pc + 1, "i") != dest:
        sys.exit(f"Changed call at {pc:x}")


for pc, dest in [
    (0x598c25, 0x59f7a6), (0x59f7d7, 0x59f956), (0x59f978, 0x59fbac),
    (0x59844f, 0x59fb3c), (0x59fb62, 0x59fbac), (0x5a0065, 0x59fbac),
    (0x598992, 0x5a001c), (0x598b48, 0x5a001c), (0x59fe99, 0x5a10e0),
    (0x5c974c, 0x5c98da), (0x5c976b, 0x5c9a24),
    (0x5d1e02, 0x59b7e4), (0x62a987, 0x59b7e4), (0x5b096c, 0x59b7e4),
]:
    check_call(pc, dest)

# RIP-relative LEA targets are in __DATA, not contiguous with __TEXT.
for pc, name in [(0x59f6d6, b"AVD_CreateAVDAccelerator"), (0x59f6f0, b"AVD_DestroyAVDAccelerator")]:
    address = 0x7ffa0c000000 + pc + 7 + word(pc + 3, "i")
    offset = 991232 + address - 0x7ffa434163e0
    if not data.startswith(name + b"\0", offset):
        sys.exit("Unexpected factory resolver")


def intel_set(base, mask, extra):
    return {base + bit for bit in range(mask.bit_length()) if mask & (1 << bit)} | {extra}


# AVDGetGPUAccelerators with EDX=0 uses unsigned (rid - base) <= 31.
default = intel_set(-word(0x59fccd, "i"), word(0x59fca2), word(0x59fd09))
for mask, extra in [(0x5a0141, 0x5a0151), (0x5a0449, 0x5a04ee), (0x5a1016, 0x5a1026)]:
    if intel_set(0x1080000, word(mask, "Q"), word(extra)) != create & set(range(0x1080000, 0x1080081)):
        sys.exit("Inconsistent multi/offline/destroy mask")
if default != {x for x in create if x > 0x1080000}:
    sys.exit("Unexpected default enumeration")
print("renderer class connect default single multi(explicit match) offline destroy")
for rid in (0x1080000, 0x1080001, 0x1080080):
    _, family, generation = mapping(rid)
    print(f"{rid:08x} {family}/{generation}", rid in connect, rid in default,
          rid in default and rid in create, rid in create, rid in create, rid in create)
print("ID predicates only. Device match requires +460=1, +458=key, +463!=0.")
print("KE1 selector 0 writes +4/+8; +c/+10/+14 from +1a8, then indirect +80.")
print("Create +438 @59f90e/5a01cd/5a0491; shared CreateContexts +18 @59b837")
for pc, needle in [(0x5bc6a0, "profile_idc"), (0x5d6cdc, "BaselineProfile"),
                   (0x616f74, "MaxFS"), (0x6122b1, "[HEVC]"), (0x59b8de, "createContexts")]:
    msg = diagnostic(pc).strip()
    if needle not in msg:
        sys.exit(f"Changed diagnostic {pc:x}")
    print(f"{pc:x}", msg)

# VideoToolbox __TEXT starts at 0x7ff81525b000. Check hvc1/dvh1 call targets.
for pc, codec in [(0x26389c, b"hvc1"), (0x2638ab, b"dvh1")]:
    off = pc - 0x25b000
    if (vt[off+1:off+5] != codec[::-1] or vt[off+7] != 0xe8 or
            pc + 12 + struct.unpack_from("<i", vt, off+8)[0] != 0x609ca9):
        sys.exit("Unexpected HEVC dictionary dispatch")
print(vt_uuid, "VT HEVC hvc1/dvh1 -> 609ca9; VTGetGVADecoderAvailability -> indirect +30")
print("AVC decode/encode, HEVC decode/encode, max dimensions and profiles: "
      "no per-ID equivalence established by these routes")

for pc, opcode in [(0x59f90e, "41ff942438040000"), (0x5a01cd, "41ff9638040000"),
                   (0x5a0491, "41ff9538040000"), (0x59b837, "ff5018"),
                   (0x5c97cd, "ff9280000000")]:
    if not data.startswith(bytes.fromhex(opcode), pc-origin):
        sys.exit(f"Unexpected indirect call at {pc:x}")
if not vt.startswith(bytes.fromhex("ff5030"), 0x673b80-0x25b000):
    sys.exit("VT GVA interface slot changed")
symbols = subprocess.check_output(["nm", vt_image], text=True)
for pc, symbol in [(0x27aacb, "_VTSelectAndCreateVideoDecoderInstance"),
                   (0x48316d, None), (0x483182, None)]:
    off = pc - 0x25b000
    dest = pc + 5 + struct.unpack_from("<i", vt, off+1)[0]
    if vt[off] != 0xe8 or (symbol and f"00007ff815{dest:06x} T {symbol}" not in symbols):
        sys.exit(f"Unexpected VT dispatch at {pc:x}")
    print(f"VT {pc:x} -> {dest:x}", symbol or "HEVC encoder frame-reordering query")
for symbol in ("SupportedProfiles", "PerProfileSupport", "MaxDecodeLevel", "IsHardwareAccelerated"):
    if not any(line.endswith("_" + symbol) and "Decoder" in line for line in symbols.splitlines()):
        sys.exit("Missing decoder capability key " + symbol)
    print("VT decoder capability key", symbol)
