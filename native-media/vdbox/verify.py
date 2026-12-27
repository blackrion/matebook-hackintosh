# SPDX-License-Identifier: MIT
"""Independent parser for the exact single-MB test vector, no decoder imports."""
import struct
import sys
from pathlib import Path


class Reader:
    def __init__(self, rbsp):
        self.bits = ''.join(f'{byte:08b}' for byte in rbsp)
        self.pos = 0

    def take(self, n):
        end = self.pos + n
        assert end <= len(self.bits)
        result = int(self.bits[self.pos:end] or "0", 2)
        self.pos = end
        return result

    def ue(self):
        n = 0
        while not self.take(1):
            n += 1
        return (1 << n) - 1 + self.take(n)

    def se(self):
        x = self.ue()
        return (x + 1) // 2 if x & 1 else -(x // 2)

    def finish(self):
        assert self.take(1) == 1 and self.take(-self.pos % 8) == 0
        assert self.pos == len(self.bits)


def frame(data):
    prefix, sps, pps, idr = data.split(b'\x00\x00\x01')
    assert prefix == b'\0' and sps.endswith(b'\0')
    sps = sps[:-1]
    assert (sps[0], pps[0], idr[0]) == (0x67, 0x68, 0x65)
    for nal in (sps, pps, idr):
        assert b'\0\0' not in nal  # no EPB needed for these samples
    s = Reader(sps[1:])
    assert (s.take(8), s.take(8), s.take(8)) == (66, 192, 10)
    assert [s.ue() for _ in range(5)] == [0, 0, 0, 0, 1]
    assert (s.take(1), s.ue(), s.ue()) == (0, 0, 0)
    assert [s.take(1) for _ in range(4)] == [1, 1, 0, 0]
    s.finish()
    p = Reader(pps[1:])
    assert (p.ue(), p.ue(), p.take(1), p.take(1), p.ue()) == (0, 0, 0, 0, 0)
    assert (p.ue(), p.ue(), p.take(1), p.take(2)) == (0, 0, 0, 0)
    assert (p.se(), p.se(), p.se()) == (0, 0, 0)
    assert (p.take(1), p.take(1), p.take(1)) == (1, 0, 0)
    p.finish()
    i = Reader(idr[1:])
    assert (i.ue(), i.ue(), i.ue()) == (0, 2, 0)
    assert (i.take(4), i.ue(), i.take(4), i.take(2)) == (0, 0, 0, 0)
    assert (i.se(), i.ue()) == (0, 1)
    header_bits = i.pos
    assert i.ue() == 25
    assert i.take(-i.pos % 8) == 0
    for count, sample in [(256, 81), (64, 90), (64, 240)]:
        assert all(i.take(8) == sample for _ in range(count))
    i.finish()
    return len(data) - len(idr), len(idr), header_bits


if not __debug__:
    sys.exit("Assertions required")
root = Path(sys.argv[1])
data = (root / "frame.264").read_bytes()
offset, length, header_bits = frame(data)
for pos in range(len(data)):
    try:
        frame(data[:pos] + bytes([data[pos] ^ 1]) + data[pos+1:])
    except (AssertionError, ValueError, IndexError):
        continue
    sys.exit(f"Undetected corruption at byte {pos}")
print("Baseline SPS/PPS/IDR I_PCM PASS", len(data), "bytes, one mutation per byte rejected")
actual = struct.unpack("<299I", (root / "decode.bin").read_bytes())
expected = struct.unpack("<299I", (root / "reference.bin").read_bytes())
for index, (a, b) in enumerate(zip(actual, expected)):
    if a != b:
        sys.exit(f"DW{index}: {a:08x} != gen125 {b:08x}")
assert actual[-12:-10] == (length, offset)
print("gen125 short-format PASS 299/299 DWORDs, BSD length/offset", length, offset)

# Xe_LPM+ layout delta only. This does not validate all Media 13 semantics.
lpm = struct.unpack("<302I", (root / "lpm.bin").read_bytes())
layout = list(expected)
layout[17] = 0x480001f8
layout[20] = 0x70020042
layout[85:85] = [0, 0, 0]
for index, (a, b) in enumerate(zip(lpm, layout)):
    if a != b:
        sys.exit(f"DW{index}: {a:08x} != Xe_LPM+ fixture {b:08x}")
# Independently verify MFX/MFD command boundaries against Intel Xe_LPM+ headers.
pos = 14
for header in (0x70010004, 0x70020042, 0x70030018, 0x70040008, 0x71260019,
               0x71250008, 0x71000013, 0x70070010, 0x70070010, 0x71020045, 0x71280005):
    assert lpm[pos] == header
    pos += (header & 0xfff) + 2
assert pos == len(lpm) - 6
print("Xe_LPM+ layout comparison PASS 302 DWORDs (offline only)")


def check_picture(long_mode, internal=False):
    # Sparse golden words, independent of gen125_pack and the C address helper.
    name = "long" if long_mode else "short"
    if internal:
        name += "-internal"
    raw = (root / (name + ".bin")).read_bytes()
    pos = 0

    def packet(header, fields=None, size=None):
        nonlocal pos
        n = size or ((header & 0xfff) + 2)
        words = [header] + [0] * (n - 1)
        for index, value in (fields or {}).items():
            words[index] = value
        for i, value in enumerate(words):
            actual, = struct.unpack_from("<I", raw, 4 * (pos + i))
            if value != actual:
                sys.exit(f"{name} {header:08x} DW{i} @{pos+i}: {actual:08x} != {value:08x}")
        pos += n

    packet(0x68000100, size=1)
    packet(0x70000003, {1: 0x20102 if long_mode else 0x202})
    packet(0x68000100, size=1)
    packet(0x70010004, {2: 0x3c00f0, 3: 0x480001f8, 4: 16, 5: 16})
    pipe = {1: 4096, 2: 1, 3: 2} if long_mode else {4: 4096, 5: 1, 6: 2}
    pipe.update({13: 8192, 14: 1, 15: 2, 16: 12288, 17: 1, 18: 2, 51: 2})
    if internal:
        pipe.update({13: 0x8000, 14: 0, 15: 0x1000, 16: 0xc000, 17: 0, 18: 0x1000})
    pipe.update({i: 4096 if i % 2 else 1 for i in range(19, 51)})
    packet(0x70020042, pipe)
    packet(0x70030018, {1: 16384, 2: 1, 3: 2, 4: 20480, 5: 1})
    packet(0x70040008, {3: 0x1000, 4: 0x4000, 6: 0x1000} if internal else
           {1: 20480, 2: 1, 3: 2, 4: 24576, 5: 1, 6: 2})
    if not long_mode:
        packet(0x71260019)
    packet(0x71250008, {1: 1})
    packet(0x71000013, {1: 1, 4: 1044, 5: 134217728, 13: 65792, 14: 32768})
    for kind in range(4):
        matrix = {i: 269488144 for i in range(2, 14 if kind < 2 else 18)}
        matrix[1] = kind
        packet(0x70070010, matrix)
    direct = {i: 32768 if i % 2 else 1 for i in range(1, 33)}
    direct.update({33: 2, 34: 28672, 35: 1, 36: 2})
    packet(0x71020045, direct)
    first = 0
    if long_mode:
        packet(0x71030009, {1: 2, 3: 0x081a0000, 5: 65536, 6: 524288, 9: 0x2d000000})
        byte, bit = divmod(8 + header_bits, 8)
        first = byte << 16 | bit
    packet(0x71280005, {1: length, 2: offset, 3: 0x20000000, 4: first | 136, 5: 2147483651})
    packet(0x13000002)
    packet(0, size=1)
    assert pos * 4 == len(raw)
    print("Xe_LPM+ offline", name, pos, "DWORDs PASS, first MB offset", hex(first))


check_picture(False)
check_picture(True)
check_picture(False, True)
check_picture(True, True)

# Optional independent check of the Intel source tree, never linked into a binary.
if len(sys.argv) == 3:
    import re

    base = Path(sys.argv[2]) / "media_softlet/agnostic/Xe_M_plus"
    stem = base / "Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus"
    header = stem.with_suffix(".h").read_text()
    constructors = stem.with_suffix(".cpp").read_text()
    mi = (base / "Xe_LPM_plus_base/hw/mhw_mi_hwcmd_xe_lpm_plus_base_next.h").read_text()
    packets = {}
    names = ("MFX_PIPE_MODE_SELECT MFX_SURFACE_STATE MFX_PIPE_BUF_ADDR_STATE "
             "MFX_IND_OBJ_BASE_ADDR_STATE MFX_BSP_BUF_BASE_ADDR_STATE MFD_AVC_DPB_STATE "
             "MFD_AVC_PICID_STATE MFX_AVC_IMG_STATE MFX_QM_STATE MFX_AVC_DIRECTMODE_STATE "
             "MFX_AVC_SLICE_STATE MFD_AVC_BSD_OBJECT MFX_WAIT MI_FLUSH_DW")
    for name in names.split():
        is_mi = name in ("MI_FLUSH_DW", "MFX_WAIT")
        body = (mi if is_mi else header).split("struct " + name + "_CMD", 1)[1]
        size = int(re.search(r"dwSize\s*=\s*(\d+)", body)[1])
        ctor = (body if is_mi else constructors).split(name + "_CMD()", 1)[1]
        opcode = int(re.search(r"DW0.Value\s*=\s*(0x\w+)", ctor)[1], 16)
        if name == "MFX_WAIT":
            opcode |= 1 << 8
        elif name == "MI_FLUSH_DW":
            opcode -= 1  # no QWord, allocation still includes padding
        packets[opcode] = size
    seen = set()
    for mode in ("short", "long", "short-internal", "long-internal"):
        raw = (root / (mode + ".bin")).read_bytes()
        cursor = 0
        while cursor < len(raw):
            opcode, = struct.unpack_from("<I", raw, cursor)
            seen.add(opcode)
            cursor += 4 * packets[opcode]
        assert cursor == len(raw)
    assert seen == packets.keys() and len(seen) == 14
    print("Intel Xe_LPM+ constructors and packet sizes PASS", len(seen))
