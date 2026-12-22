"""Offline AML compiler. Synthetic namespace supplies only OEM parent objects."""

import argparse, struct, subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
IDS = [32, 0, 2, 4, 6, 8, 10, 12, 14, 16, 17, 24, 25, 33, 40, 41]


MADT_LENGTH = {0: 8, 1: 12, 2: 10, 3: 8, 4: 6, 5: 12, 9: 16, 10: 12}


def madt(data):
    if (
        len(data) < 44
        or data[:4] != b"APIC"
        or int.from_bytes(data[4:8], "little") != len(data)
        or sum(data) % 256
    ):
        raise ValueError("invalid MADT header/checksum")
    ids = []
    other = bytearray()
    pos = 44
    nmi = False
    while pos < len(data):
        kind, size = (
            struct.unpack_from("BB", data, pos) if pos + 2 <= len(data) else (-1, 0)
        )
        if kind not in MADT_LENGTH:
            raise ValueError(f"unsupported MADT type {kind}")
        if size != MADT_LENGTH[kind] or pos + size > len(data):
            raise ValueError(f"invalid MADT length for type {kind}")
        if kind in (0, 4):
            raise ValueError("mixed APIC and x2APIC topology")
        record = data[pos : pos + size]
        pos += size
        if kind == 9:
            cpu, flags = struct.unpack_from("<II", record, 4)
            if flags & 1:
                ids.append(cpu)
        elif kind == 10:
            nmi = True
        else:
            other.extend(record)
    if not nmi or sorted(ids) != sorted(IDS + [64, 66]):
        raise ValueError("unexpected FLMH topology")
    out = bytearray(data[:44])
    for slot, cpu in enumerate(IDS + [255] * 32):
        out.extend(struct.pack("<BBBBI", 0, 8, slot, cpu, cpu != 255))
    out += other + bytes([4, 6, 255, 13, 0, 1])
    struct.pack_into("<I", out, 4, len(out))
    out[9] = 0
    out[9] = -sum(out) % 256
    return bytes(out)


def build(out, oem=None):
    out.mkdir(parents=True, exist_ok=True)
    inputs = [HERE.parents[2] / "tests/namespace.dsl", *sorted(HERE.glob("*/*.dsl"))]
    tables = []
    for path in inputs:
        subprocess.run(
            ["iasl", "-ve", "-p", out / path.stem, path],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        tables.append(out / (path.stem + ".aml"))
    r = subprocess.run(
        ["acpiexec", "-dt", "-l", "-b", "quit", *tables],
        input="",
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=True,
    )
    if (
        "Error" in r.stdout
        or "AE_" in r.stdout
        or "successfully acquired and loaded" not in r.stdout
    ):
        raise ValueError(r.stdout)
    if oem:
        (out / "APIC-FLMH-BSP0.aml").write_bytes(madt(oem.read_bytes()))
    print(len(tables) - 1, "SSDTs loaded with synthetic DSDT")


if __name__ == "__main__":
    a = argparse.ArgumentParser()
    a.add_argument("out", type=Path)
    a.add_argument("--oem", type=Path)
    args = a.parse_args()
    build(args.out, args.oem)
