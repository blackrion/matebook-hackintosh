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
from contextlib import ExitStack
import ctypes as ct
import math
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


def merge_vulkan(key: NvpcKey, payloads: list[bytes], max_bytes: int) -> bytes:
    """Use the same 64-bit Intel ICD entry point as the plugin, or the system Vulkan loader."""
    if ct.sizeof(ct.c_void_p) != 8:
        raise RuntimeError("Vulkan merge requires a 64-bit process")
    ptr, u32, size = ct.c_void_p, ct.c_uint32, ct.c_size_t
    icd = "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib"
    if sys.platform == "darwin" and os.path.isfile(icd):
        gipa = ct.CDLL(icd).vk_icdGetInstanceProcAddr
    else:
        loader = "libvulkan.1.dylib" if sys.platform == "darwin" else "libvulkan.so.1"
        gipa = ct.CDLL(loader).vkGetInstanceProcAddr
    gipa.argtypes, gipa.restype = [ptr, ct.c_char_p], ptr
    instance = ptr()

    def proc(name, result, *args):
        address = gipa(instance, name.encode("ascii"))
        if not address:
            raise RuntimeError(f"missing {name}")
        return ct.CFUNCTYPE(result, *args)(address)

    def check(name, result):
        if result != 0:  # Never accept VK_INCOMPLETE or publish a truncated cache.
            raise RuntimeError(f"{name} returned VkResult {result}")

    class ApplicationInfo(ct.Structure):
        _fields_ = [("sType", u32), ("next", ptr), ("name", ct.c_char_p), ("version", u32),
                    ("engine", ptr), ("engineVersion", u32), ("apiVersion", u32)]

    header = [("sType", u32), ("next", ptr), ("flags", u32)]
    extensions = [("layerCount", u32), ("layers", ptr), ("extensionCount", u32), ("extensions", ptr)]

    class InstanceInfo(ct.Structure):
        _fields_ = header + [("app", ct.POINTER(ApplicationInfo))] + extensions

    class Properties(ct.Structure):
        # VkPhysicalDeviceProperties has a fixed ABI. Only its prefix is needed.
        _fields_ = [("api", u32), ("driver", u32), ("vendor", u32), ("device", u32),
                    ("type", u32), ("name", ct.c_char * 256), ("uuid", ct.c_ubyte * 16),
                    ("limitsAndSparseProperties", ct.c_uint64 * 128)]

    class QueueInfo(ct.Structure):
        _fields_ = header + [("family", u32), ("count", u32), ("priorities", ct.POINTER(ct.c_float))]

    class DeviceInfo(ct.Structure):
        _fields_ = header + [("count", u32), ("queues", ct.POINTER(QueueInfo))] + extensions + [("features", ptr)]

    class CacheInfo(ct.Structure):
        _fields_ = header + [("length", size), ("initial", ct.c_char_p)]

    with ExitStack() as cleanup:
        app = ApplicationInfo(0, None, b"nvpc_seed_tool", 1, None, 0, (1 << 22) | (3 << 12))
        info = InstanceInfo(1, None, 0, ct.pointer(app))
        create_instance = proc("vkCreateInstance", ct.c_int, ptr, ptr, ptr)
        check("vkCreateInstance", create_instance(ct.byref(info), None, ct.byref(instance)))
        cleanup.callback(proc("vkDestroyInstance", None, ptr, ptr), instance, None)
        enumerate_devices = proc("vkEnumeratePhysicalDevices", ct.c_int, ptr, ptr, ptr)
        properties = proc("vkGetPhysicalDeviceProperties", None, ptr, ptr)
        count = u32()
        check("vkEnumeratePhysicalDevices", enumerate_devices(instance, ct.byref(count), None))
        devices = (ptr * count.value)()
        check("vkEnumeratePhysicalDevices", enumerate_devices(instance, ct.byref(count), devices))
        for physical in devices[:count.value]:
            props = Properties()
            properties(physical, ct.byref(props))
            if (props.vendor, props.device, props.driver, bytes(props.uuid)) == (key.vendor, key.device, key.driver, key.uuid):
                break
        else:
            raise RuntimeError("no Vulkan device matching vendor, device, driver and pipeline cache UUID")

        queue = QueueInfo(2, None, 0, 0, 1, ct.pointer(ct.c_float(1)))
        device_info = DeviceInfo(3, None, 0, 1, ct.pointer(queue))
        device = ptr()
        create_device = proc("vkCreateDevice", ct.c_int, ptr, ptr, ptr, ptr)
        check("vkCreateDevice", create_device(physical, ct.byref(device_info), None, ct.byref(device)))
        cleanup.callback(proc("vkDestroyDevice", None, ptr, ptr), device, None)
        create = proc("vkCreatePipelineCache", ct.c_int, ptr, ptr, ptr, ptr)
        destroy = proc("vkDestroyPipelineCache", None, ptr, ptr, ptr)
        merge = proc("vkMergePipelineCaches", ct.c_int, ptr, ptr, u32, ptr)
        export = proc("vkGetPipelineCacheData", ct.c_int, ptr, ptr, ptr, ptr)

        def make_cache(data):
            ci = CacheInfo(17, None, 0, len(data), data or None)
            cache = ptr()
            check("vkCreatePipelineCache", create(device, ct.byref(ci), None, ct.byref(cache)))
            cleanup.callback(destroy, device, cache, None)
            return cache

        dst = make_cache(b"")
        sources = (ptr * len(payloads))(*(make_cache(data) for data in payloads))
        check("vkMergePipelineCaches", merge(device, dst, len(sources), sources))
        n = size()
        check("vkGetPipelineCacheData", export(device, dst, ct.byref(n), None))
        if n.value > max_bytes:
            raise ValueError("merged Vulkan cache exceeds --max-mb")
        buf = ct.create_string_buffer(n.value)
        check("vkGetPipelineCacheData", export(device, dst, ct.byref(n), buf))
        return buf.raw[:n.value]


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
        try:
            remaining = memoryview(blob)
            while remaining:
                n = os.write(fd, remaining)
                if n <= 0:
                    raise OSError("short write publishing seed")
                remaining = remaining[n:]
            os.fchmod(fd, 0o644)
            os.fsync(fd)
        finally:
            os.close(fd)
        if tmp_path.stat().st_size != len(blob):
            raise ValueError("temporary seed length mismatch")
        verified = parse_nvpc(tmp_path)
        if verified.key.raw != blob[:NVPC_KEY_SIZE] or verified.vk_payload != blob[NVPC_HEADER_SIZE:-VCF1_FOOTER_SIZE]:
            raise ValueError("temporary seed content mismatch")
        os.replace(tmp_path, dst)
    except BaseException:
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

    if not math.isfinite(args.max_mb) or args.max_mb <= 0:
        print("ERROR: invalid --max-mb", file=sys.stderr)
        return 2
    max_bytes = int(min(args.max_mb * (1 << 20), NVPC_LIMIT)) - NVPC_HEADER_SIZE - VCF1_FOOTER_SIZE
    if max_bytes < _VK_HDR_STRUCT.size:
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
    # VUID-00768/00769: only the driver can produce new initial cache data.
    payloads = [nf.vk_payload for nf in selected_group]
    out_path = Path(args.output).expanduser()
    try:
        vk_blob = payloads[0] if len(payloads) == 1 else merge_vulkan(key, payloads, max_bytes)
        if len(vk_blob) > max_bytes:
            raise ValueError("seed exceeds --max-mb (including header and footer)")
        out_blob = pack_nvpc(key, vk_blob)
        write_atomic_readonly_friendly(out_path, out_blob)
    except (OSError, AttributeError, RuntimeError, ValueError) as exc:
        print(f"ERROR: cannot publish Vulkan seed: {exc}", file=sys.stderr)
        return 1
    print(
        f"MERGED {len(selected_group)} files (skipped={skipped}) -> {out_path} "
        f"({len(out_blob)} bytes, dev={key.vendor:#06x}:{key.device:#06x}, "
        f"key={key.sha256_hex[:16]}...)"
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
