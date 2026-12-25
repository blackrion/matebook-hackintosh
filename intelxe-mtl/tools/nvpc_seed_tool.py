#!/usr/bin/env python3
"""Inspect and merge NVMTLDriver Vulkan pipeline caches (.nvpc) into a read-only seed.nvpc.

Wire format (little-endian, matching intelxe-mtl/nullmoth/plugin/nvmtl_pipeline_cache.h):
  - nvpc_key (72 bytes):
      magic[4] = b"NVPC", version=1, headerBytes=112, vendor, device, driver, uuid[16], env[32]
  - nvpc_header (112 bytes):
      nvpc_key + uint64 bytes + uint8 sha256[32]
  - Vulkan VkPipelineCache payload (`bytes` bytes):
      VkPipelineCacheHeaderVersionOne (32 bytes: headerSize=32, headerVersion=1, vendor, device, uuid[16])
      + Mesa vk_pipeline_cache serialized objects:
        uint32 count
        repeated `count` times:
          align4, uint32 type, uint32 key_size, uint32 data_size, key[key_size], align8, data[data_size]
  - VCF1 footer (16 bytes, matching nvmtl_cache_file.h):
      uint32 magic = 0x31464356 ("VCF1"), uint32 payload_len, uint64 fnv1a64(payload)
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile

NVPC_LIMIT = 32 << 20
NVPC_HEADER_SIZE = 112
NVPC_KEY_SIZE = 72
VCF1_FOOTER_SIZE = 16
VCF1_MAGIC = 0x31464356
NVPC_MAX = NVPC_LIMIT - NVPC_HEADER_SIZE - VCF1_FOOTER_SIZE

_KEY_STRUCT = struct.Struct("<4sIIIII16s32s")
_HDR_TAIL_STRUCT = struct.Struct("<Q32s")
_VK_HDR_STRUCT = struct.Struct("<IIII16s")
_FOOTER_STRUCT = struct.Struct("<IIQ")
_OBJ_HDR_STRUCT = struct.Struct("<III")


def fnv1a64(data: bytes | memoryview) -> int:
    h = 1469598103934665603
    mask = 0xFFFFFFFFFFFFFFFF
    for b in data:
        h = ((h ^ b) * 1099511628211) & mask
    return h


def _align(val: int, boundary: int) -> int:
    return (val + boundary - 1) & ~(boundary - 1)


@dataclass(frozen=True)
class NvpcKey:
    raw: bytes
    vendor: int
    device: int
    driver: int
    uuid: bytes
    env: bytes

    @property
    def sha256_hex(self) -> str:
        return hashlib.sha256(self.raw).hexdigest()


@dataclass
class NvpcFile:
    path: Path
    key: NvpcKey
    vk_payload: bytes


@dataclass
class MesaCacheObject:
    obj_type: int
    key: bytes
    data: bytes


def parse_nvpc(path: Path) -> NvpcFile:
    raw = path.read_bytes()
    if len(raw) > NVPC_LIMIT:
        raise ValueError(f"exceeds NVPC_LIMIT ({len(raw)} > {NVPC_LIMIT})")
    if len(raw) < NVPC_HEADER_SIZE + 32 + VCF1_FOOTER_SIZE:
        raise ValueError(f"file too short ({len(raw)} bytes)")

    payload_end = len(raw) - VCF1_FOOTER_SIZE
    f_magic, f_len, f_hash = _FOOTER_STRUCT.unpack_from(raw, payload_end)
    if f_magic != VCF1_MAGIC:
        raise ValueError(f"bad VCF1 footer magic {f_magic:#x}")
    if f_len != payload_end:
        raise ValueError(f"VCF1 length mismatch ({f_len} != {payload_end})")
    calc_hash = fnv1a64(memoryview(raw)[:payload_end])
    if calc_hash != f_hash:
        raise ValueError(f"VCF1 FNV-1a mismatch ({calc_hash:#x} != {f_hash:#x})")

    key_bytes = raw[:NVPC_KEY_SIZE]
    magic, version, hdr_bytes, vendor, device, driver, uuid, env = _KEY_STRUCT.unpack(key_bytes)
    if magic != b"NVPC" or version != 1 or hdr_bytes != NVPC_HEADER_SIZE:
        raise ValueError(f"bad NVPC header (magic={magic!r} version={version} hdr_bytes={hdr_bytes})")

    vk_bytes, vk_sha = _HDR_TAIL_STRUCT.unpack_from(raw, NVPC_KEY_SIZE)
    vk_payload = raw[NVPC_HEADER_SIZE:payload_end]
    if vk_bytes != len(vk_payload):
        raise ValueError(f"NVPC payload length mismatch ({vk_bytes} != {len(vk_payload)})")
    if hashlib.sha256(vk_payload).digest() != vk_sha:
        raise ValueError("NVPC payload SHA-256 mismatch")

    vk_hsize, vk_hver, vk_vendor, vk_device, vk_uuid = _VK_HDR_STRUCT.unpack_from(vk_payload, 0)
    if (
        vk_hsize != 32
        or vk_hver != 1
        or vk_vendor != vendor
        or vk_device != device
        or vk_uuid != uuid
    ):
        raise ValueError("inner VkPipelineCacheHeaderVersionOne mismatch")

    return NvpcFile(
        path=path,
        key=NvpcKey(raw=key_bytes, vendor=vendor, device=device, driver=driver, uuid=uuid, env=env),
        vk_payload=vk_payload,
    )


def parse_mesa_objects(vk_payload: bytes) -> list[MesaCacheObject]:
    """Parse Mesa vk_pipeline_cache serialized objects following the 32-byte Vulkan header."""
    if len(vk_payload) < 36:
        raise ValueError("Vulkan pipeline cache too short for Mesa object count")
    (count,) = struct.unpack_from("<I", vk_payload, 32)
    pos = 36
    objs: list[MesaCacheObject] = []
    for i in range(count):
        pos = _align(pos, 4)
        if pos + _OBJ_HDR_STRUCT.size > len(vk_payload):
            raise ValueError(f"truncated Mesa object header at index {i}")
        obj_type, ksz, dsz = _OBJ_HDR_STRUCT.unpack_from(vk_payload, pos)
        key_start = pos + _OBJ_HDR_STRUCT.size
        key_end = key_start + ksz
        data_start = _align(key_end, 8)
        data_end = data_start + dsz
        if data_end > len(vk_payload):
            raise ValueError(f"truncated Mesa object body at index {i} ({data_end} > {len(vk_payload)})")
        objs.append(MesaCacheObject(obj_type=obj_type, key=vk_payload[key_start:key_end], data=vk_payload[data_start:data_end]))
        pos = data_end
    if pos != len(vk_payload):
        raise ValueError(f"unexpected trailing bytes in Mesa pipeline cache ({len(vk_payload) - pos})")
    return objs


def serialize_mesa_cache(vk_header: bytes, objs: list[MesaCacheObject], max_bytes: int) -> tuple[bytes, int]:
    """Serialize deduplicated Mesa vk_pipeline_cache objects up to max_bytes."""
    assert len(vk_header) == 32
    out = bytearray(vk_header)
    out.extend(struct.pack("<I", 0))  # placeholder for count
    included = 0
    for obj in objs:
        start_pos = _align(len(out), 4)
        hdr_pad = start_pos - len(out)
        key_end = start_pos + _OBJ_HDR_STRUCT.size + len(obj.key)
        data_start = _align(key_end, 8)
        data_pad = data_start - key_end
        end_pos = data_start + len(obj.data)
        if end_pos > max_bytes:
            break
        if hdr_pad:
            out.extend(b"\x00" * hdr_pad)
        out.extend(_OBJ_HDR_STRUCT.pack(obj.obj_type, len(obj.key), len(obj.data)))
        out.extend(obj.key)
        if data_pad:
            out.extend(b"\x00" * data_pad)
        out.extend(obj.data)
        included += 1
    struct.pack_into("<I", out, 32, included)
    return bytes(out), included


def pack_nvpc(key: NvpcKey, vk_payload: bytes) -> bytes:
    if len(vk_payload) < 32 or len(vk_payload) > NVPC_MAX:
        raise ValueError(f"invalid Vulkan payload length {len(vk_payload)}")
    sha = hashlib.sha256(vk_payload).digest()
    body = key.raw + _HDR_TAIL_STRUCT.pack(len(vk_payload), sha) + vk_payload
    footer = _FOOTER_STRUCT.pack(VCF1_MAGIC, len(body), fnv1a64(body))
    return body + footer


def write_atomic_readonly_friendly(dst: Path, blob: bytes) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dst.name}.tmp-", dir=str(dst.parent))
    tmp_path = Path(tmp_name)
    try:
        os.write(fd, blob)
        os.close(fd)
        fd = -1
        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, dst)
    except BaseException:
        if fd >= 0:
            os.close(fd)
        tmp_path.unlink(missing_ok=True)
        raise


def collect_inputs(files: list[str], dirs: list[str]) -> list[Path]:
    paths: list[Path] = []
    seen: set[Path] = set()
    for f in files:
        p = Path(f).expanduser().resolve()
        if p not in seen:
            seen.add(p)
            paths.append(p)
    for d in dirs:
        root = Path(d).expanduser().resolve()
        if root.is_dir():
            for p in sorted(root.rglob("*.nvpc")):
                if p.is_file() and not p.is_symlink() and p not in seen:
                    seen.add(p)
                    paths.append(p)
    return paths


def cmd_inspect(args: argparse.Namespace) -> int:
    rc = 0
    for f in args.files:
        p = Path(f).expanduser()
        try:
            nf = parse_nvpc(p)
            extra = ""
            try:
                objs = parse_mesa_objects(nf.vk_payload)
                extra = f" mesa_objs={len(objs)}"
            except ValueError:
                extra = " mesa_objs=raw"
            print(
                f"OK  {p}: size={p.stat().st_size} vk_bytes={len(nf.vk_payload)} "
                f"dev={nf.key.vendor:#06x}:{nf.key.device:#06x} drv={nf.key.driver:#x} "
                f"uuid={nf.key.uuid.hex()} key={nf.key.sha256_hex[:16]}...{extra}"
            )
        except Exception as exc:
            print(f"BAD {p}: {exc}", file=sys.stderr)
            rc = 1
    return rc


def cmd_merge(args: argparse.Namespace) -> int:
    inputs = collect_inputs(args.inputs, args.dir)
    if not inputs:
        print("ERROR: no input .nvpc files provided", file=sys.stderr)
        return 2

    max_bytes = min(NVPC_MAX, int(args.max_mb * (1 << 20)) - NVPC_HEADER_SIZE - VCF1_FOOTER_SIZE)
    if max_bytes < 64:
        print("ERROR: --max-mb too small", file=sys.stderr)
        return 2

    valid: list[NvpcFile] = []
    skipped = 0
    for p in inputs:
        try:
            valid.append(parse_nvpc(p))
        except Exception as exc:
            skipped += 1
            print(f"WARN: skipping invalid {p}: {exc}", file=sys.stderr)

    if not valid:
        print("ERROR: no valid .nvpc inputs found", file=sys.stderr)
        return 1

    if args.device is not None:
        want_dev = int(args.device, 0)
        valid = [v for v in valid if v.key.device == want_dev]
        if not valid:
            print(f"ERROR: no inputs match --device {want_dev:#x}", file=sys.stderr)
            return 1

    if args.key_prefix:
        prefix = args.key_prefix.lower()
        valid = [v for v in valid if v.key.sha256_hex.startswith(prefix)]
        if not valid:
            print(f"ERROR: no inputs match --key-prefix {prefix}", file=sys.stderr)
            return 1

    # Strictly enforce a single nvpc_key across merged caches (never mix GPU/driver/UUID/env).
    by_key: dict[bytes, list[NvpcFile]] = {}
    for v in valid:
        by_key.setdefault(v.key.raw, []).append(v)

    if len(by_key) > 1:
        if not args.pick_largest_key:
            print("ERROR: inputs span multiple NVPC keys (refusing to mix GPU/driver/UUID/env):", file=sys.stderr)
            for kbytes, group in sorted(by_key.items(), key=lambda kv: -sum(len(g.vk_payload) for g in kv[1])):
                k = group[0].key
                print(
                    f"  key={k.sha256_hex[:16]} dev={k.vendor:#06x}:{k.device:#06x} "
                    f"drv={k.driver:#x} files={len(group)} bytes={sum(len(g.vk_payload) for g in group)}",
                    file=sys.stderr,
                )
            print("Pass --key-prefix <hex> or --pick-largest-key to select one key.", file=sys.stderr)
            return 1
        selected_group = max(by_key.values(), key=lambda grp: (len(grp), sum(len(g.vk_payload) for g in grp)))
    else:
        selected_group = next(iter(by_key.values()))

    key = selected_group[0].key
    vk_header = selected_group[0].vk_payload[:32]

    # Single raw (non-Mesa) file pass-through; multi-file or Mesa caches deduplicate by object key.
    merged_objs: dict[tuple[int, bytes], MesaCacheObject] = {}
    mesa_ok = True
    total_seen = 0
    for nf in selected_group:
        try:
            objs = parse_mesa_objects(nf.vk_payload)
        except ValueError:
            mesa_ok = False
            break
        for obj in objs:
            total_seen += 1
            dedup_key = (obj.obj_type, obj.key)
            if dedup_key not in merged_objs:
                merged_objs[dedup_key] = obj

    if mesa_ok:
        vk_blob, included = serialize_mesa_cache(vk_header, list(merged_objs.values()), max_bytes)
    elif len(selected_group) == 1:
        vk_blob = selected_group[0].vk_payload
        included = 1
        total_seen = 1
    else:
        print("ERROR: cannot merge multiple non-Mesa raw .nvpc payloads", file=sys.stderr)
        return 1

    out_blob = pack_nvpc(key, vk_blob)
    out_path = Path(args.output).expanduser()
    write_atomic_readonly_friendly(out_path, out_blob)
    # Self-verify written file
    verified = parse_nvpc(out_path)
    assert verified.key.raw == key.raw
    print(
        f"MERGED {len(selected_group)} files (skipped={skipped}) -> {out_path} "
        f"({len(out_blob)} bytes, dev={key.vendor:#06x}:{key.device:#06x}, "
        f"key={key.sha256_hex[:16]}..., objects={included}/{len(merged_objs)} unique from {total_seen} total)"
    )
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="Inspect and merge NVMTLDriver .nvpc pipeline seed caches")
    sub = p.add_subparsers(dest="cmd", required=True)

    sp_i = sub.add_parser("inspect", help="Validate and inspect one or more .nvpc files")
    sp_i.add_argument("files", nargs="+", help="Path(s) to .nvpc files")
    sp_i.set_defaults(func=cmd_inspect)

    sp_m = sub.add_parser("merge", help="Merge compatible .nvpc files into a deduplicated seed.nvpc")
    sp_m.add_argument("-o", "--output", required=True, help="Output seed.nvpc path")
    sp_m.add_argument("inputs", nargs="*", help="Input .nvpc files")
    sp_m.add_argument("--dir", action="append", default=[], help="Recursively scan directory for *.nvpc")
    sp_m.add_argument("--device", help="Filter by PCI device ID (e.g. 0x7d55 or 0xe20b)")
    sp_m.add_argument("--key-prefix", help="Filter by NVPC key SHA-256 hex prefix")
    sp_m.add_argument("--pick-largest-key", action="store_true", help="Automatically choose the dominant NVPC key")
    sp_m.add_argument("--max-mb", type=float, default=32.0, help="Maximum output size in MiB (default: 32)")
    sp_m.set_defaults(func=cmd_merge)

    args = p.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
