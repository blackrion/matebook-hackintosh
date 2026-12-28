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
    (0x59f533, 0x59f631, "b249216629167c38dd2c9e5fe225f8a290e122e64e73280b1360a5f5f8bf5211"),
    (0x5a0a84, 0x5a0d63, "6893b9494d27716089e5e10b78755bfa7c840ecafc03ac9b2ce5ce739c62bcad"),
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

# Follow the destination pointers through selector 0. In particular the +8
# read on r10 below is a capability record payload, not the generation.
for pc, code in [
    (0x5c972b, "4c8d7304"),                         # &out[4]
    (0x5c9742, "488d53084c89ff4c89f6"),            # &out[8], this, &out[4]
    (0x5c99eb, "b904000000890e8902"),              # store family and generation
    (0x5c975c, "488d730c488d5310488d4b144c89ff"),  # separate outputs
    (0x5c9ae1, "4d8b52084983fa02410f44f14983fa04450f44c1eb0949837a0801410f44f1"),
    (0x5c9b08, "31c04109f0741183fe01ba0100000083daff8911"),
    (0x5c9792, "c785c0f7ffff020000004c89b5c8f7ffff"),
    (0x5c97a3, "498b9798010000498b8fa0010000"),    # interface, instance
    (0x5c98ab, "8b85d4f7ffff894318"),              # result count
    (0x5c98bb, "4883c31c488db5d8f7ffffba00080000"),
    (0x5bc64a, "8b502c83fa01752c8b5004448b803008000081fa90000000752f"),
    (0x5bc693, "4585c0753831c9807d84007430"),
    (0x616ed5, "488d15142803008b14028d730439d70f4ef3"),
    (0x616f6e, "41f6c6047415"),
    (0x6121f4, "488b9f48682400488b43188bb0100e000039b72c0300007308"),
    (0x612215, "8b90140e0000399730030000733a"),
    (0x612266, "3d763032347516488b43188bb02c0e00008b90300e000089f009d07504"),
]:
    if not data.startswith(bytes.fromhex(code), pc-origin):
        sys.exit(f"Capability operand changed at {pc:x}")
check_call(0x611f41, 0x6121ee)
if (target(0x5c9a00, 1) != 0x5c992b or mapping(0x1080001)[1:] != (4, 2)
        or mapping(0x1080080)[1:] != (4, 8)):
    sys.exit("Changed Intel generation routes")
for pc, needle in [(0x5bc67e, "chroma_format_idc"), (0x612241, "input frame size")]:
    if needle not in diagnostic(pc):
        sys.exit(f"Unexpected capability diagnostic {pc:x}")
table = 0x616edc + word(0x616ed8, "i")
print("AVC level MaxFS table", hex(table), [word(table + 4*i) for i in range(20)])
print("4/2 vs 4/8: selector 0 returns class separately from +1a8 records and +80 reply.")
print("AVC: SPS chroma != 1, profile 144 or conditional field rejection; MaxFS is level data.")
print("HEVC: SPS dimensions vs context +32c/+330; 420v rejects nonzero depth-minus-8.")
print("No renderer-specific maxima, Main10 or profile support inferred from these checks.")

# Decode the two relative path entries and the CFString payloads referenced by
# LoadAllGPUAccelerators. Offsets apply only to this --no-locals cache extract.
paths = 0x59f57e + word(0x59f57a, "i")
for i, prefix in enumerate((b"/Library/GPUBundles/", b"/System/Library/Extensions/")):
    if not data.startswith(prefix + b"\0", target(paths, i) - origin):
        sys.exit("Changed PluginConnect search order")
for pc, key in [(0x5a0a84, b"IODVDBundleName"), (0x5a0c24, b"IOVARendererID"),
                (0x5a0d0b, b"IOGVACodec")]:
    cf = 0xc000000 + pc + 7 + word(pc + 3, "i")
    ptr, length = struct.unpack_from("<QQ", data, 962560 + cf - 0x413a5b80 + 16)
    if length != len(key) or not data.startswith(key + b"\0", (ptr & 0xffffffff) - 0xc57c000):
        sys.exit(f"Changed IORegistry key at {pc:x}")
if diagnostic(0x5a0b34) != "%s%s%s" or diagnostic(0x5a0b3e) != ".bundle/Contents/MacOS/":
    sys.exit("Changed VA path construction")
print("25G342 AppleGVA registry keys, relative executable and both search roots PASS")

if len(sys.argv) == 4:
    vpa = Path(sys.argv[3])
    if "8634C819-36D7-3FB1-95C7-2DE87F15E99F" not in subprocess.check_output(
            ["dwarfdump", "--uuid", vpa], text=True):
        sys.exit("Unsupported AppleVPA UUID")
    buf = vpa.read_bytes()
    if hashlib.sha256(buf[4096:249856]).hexdigest() != "73c782e06d2400fc53cb70f2587c72a9896e844d3980139241f7a7cc5d6452bd":
        sys.exit("Unreviewed AppleVPA text")
    for literal in (b"IODVDBundleName", b"IOVARendererID", b"IOGVACodec",
                    b"%s.bundle/Contents/MacOS/%s", b"AVD_CreateAVDAccelerator"):
        if literal + b"\0" not in buf:
            sys.exit(f"Missing AppleVPA literal {literal!r}")
    print("25G342 AppleVPA image and VA literals PASS")
