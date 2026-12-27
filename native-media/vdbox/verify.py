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
    assert (i.se(), i.ue(), i.ue()) == (0, 1, 25)
    assert i.take(-i.pos % 8) == 0
    for count, sample in [(256, 81), (64, 90), (64, 240)]:
        assert all(i.take(8) == sample for _ in range(count))
    i.finish()
    return len(data) - len(idr), len(idr)


if not __debug__:
    sys.exit("Assertions required")
root = Path(sys.argv[1])
data = (root / "frame.264").read_bytes()
offset, length = frame(data)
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
