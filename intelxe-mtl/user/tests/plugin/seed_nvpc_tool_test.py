#!/usr/bin/env python3
"""Unit tests for intelxe-mtl/tools/nvpc_seed_tool.py."""
from __future__ import annotations

import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parents[3] / "tools"
sys.path.insert(0, str(TOOLS_DIR))
import nvpc_seed_tool as tool  # noqa: E402


def make_key(device: int = 0x7D55, driver: int = 0x06863063, env_byte: int = 0x11) -> tool.NvpcKey:
    uuid = bytes(range(0xA0, 0xB0))
    env = bytes([env_byte]) * 32
    raw = tool._KEY_STRUCT.pack(b"NVPC", 1, 112, 0x8086, device, driver, uuid, env)
    return tool.NvpcKey(raw=raw, vendor=0x8086, device=device, driver=driver, uuid=uuid, env=env)


def make_mesa_nvpc(key: tool.NvpcKey, items: list[tuple[bytes, bytes]]) -> bytes:
    vk_hdr = tool._VK_HDR_STRUCT.pack(32, 1, key.vendor, key.device, key.uuid)
    # Fixtures only. Non-zero padding catches any attempt to reserialize the payload.
    data = bytearray(vk_hdr + struct.pack("<I", len(items)))
    for k, v in items:
        data.extend(b"\xa5" * (-len(data) % 4))
        data.extend(struct.pack("<III", 0xFFFFFFFF, 32, len(v)))
        data.extend(hashlib.sha256(k).digest())
        data.extend(b"\x5a" * (-len(data) % 8))
        data.extend(v)
    return tool.pack_nvpc(key, bytes(data))


class NvpcSeedToolTest(unittest.TestCase):
    def test_passthrough_and_limit(self) -> None:
        with tempfile.TemporaryDirectory() as td, mock.patch.object(tool, "merge_vulkan") as merge:
            src, dst = Path(td) / "src.nvpc", Path(td) / "seed.nvpc"
            blob = make_mesa_nvpc(make_key(), [(b"dup", b"A"), (b"dup", b"B")])
            src.write_bytes(blob)
            args = ["merge", "-o", str(dst), str(src), "--max-mb"]
            self.assertEqual(tool.main(args + [str(len(blob) / 2**20)]), 0)
            self.assertEqual(dst.read_bytes(), blob)
            dst.write_bytes(b"old")
            self.assertNotEqual(tool.main(args + [str((len(blob) - 1) / 2**20)]), 0)
            self.assertEqual(dst.read_bytes(), b"old")
            merge.assert_not_called()

    def test_no_vulkan_preserves_old_seed(self) -> None:
        with tempfile.TemporaryDirectory() as td, mock.patch.object(tool.ct, "CDLL", side_effect=OSError("no Vulkan")):
            a, b, out = (Path(td) / name for name in ("a", "b", "seed"))
            for f in (a, b):
                f.write_bytes(make_mesa_nvpc(make_key(), [(b"test", f.name.encode())]))
            out.write_bytes(b"old")
            self.assertNotEqual(tool.main(["merge", "-o", str(out), str(a), str(b)]), 0)
            self.assertEqual(out.read_bytes(), b"old")

    def test_short_writes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "seed.nvpc"
            blob = make_mesa_nvpc(make_key(), [(b"test", b"value")])
            write = tool.os.write
            with mock.patch.object(tool.os, "write", side_effect=lambda fd, data: write(fd, data[:17])):
                tool.write_atomic_readonly_friendly(out, blob)
            self.assertEqual(out.read_bytes(), blob)

    def test_failed_write_or_verification_keeps_old_seed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "seed.nvpc"
            out.write_bytes(b"old")
            blob = make_mesa_nvpc(make_key(), [(b"test", b"value")])
            for failure in (0, -1, OSError("disk full")):
                with self.subTest(failure=failure), mock.patch.object(tool.os, "write", side_effect=[17, failure]):
                    with self.assertRaises(OSError):
                        tool.write_atomic_readonly_friendly(out, blob)
                    self.assertEqual(out.read_bytes(), b"old")
                    self.assertEqual(list(Path(td).iterdir()), [out])
            with mock.patch.object(tool.os, "write", return_value=len(blob)), self.assertRaises(ValueError):
                tool.write_atomic_readonly_friendly(out, blob)
            with mock.patch.object(tool.os, "fsync", side_effect=OSError("fsync")), self.assertRaises(OSError):
                tool.write_atomic_readonly_friendly(out, blob)
            with self.assertRaises(ValueError):
                tool.write_atomic_readonly_friendly(out, blob[:-1] + bytes([blob[-1] ^ 1]))
            self.assertEqual(out.read_bytes(), b"old")
            self.assertEqual(list(Path(td).iterdir()), [out])

    def test_merge_dedup_and_inspect(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nvpc-tool-test-") as td:
            d = Path(td)
            k = make_key(0x7D55)
            f1 = d / "a.nvpc"
            f2 = d / "b.nvpc"
            corrupt = d / "corrupt.nvpc"
            out = d / "seed.nvpc"

            f1.write_bytes(make_mesa_nvpc(k, [(b"s1", b"A" * 17), (b"shared", b"S" * 33)]))
            f2.write_bytes(make_mesa_nvpc(k, [(b"shared", b"S" * 33), (b"s2", b"B" * 40)]))
            corrupt.write_bytes(b"not a valid nvpc file")

            exported = make_mesa_nvpc(k, [(b"s1", b"A"), (b"shared", b"S"), (b"s2", b"B")])
            with mock.patch.object(tool, "merge_vulkan", return_value=exported[112:-16]) as merge:
                rc = tool.main(["merge", "-o", str(out), str(f1), str(f2), str(corrupt)])
                merge.assert_called_once_with(k, [tool.parse_nvpc(f).vk_payload for f in (f1, f2)], tool.NVPC_MAX)
            self.assertEqual(out.read_bytes(), exported)
            self.assertEqual(rc, 0)
            self.assertTrue(out.is_file())
            self.assertEqual(out.stat().st_mode & 0o777, 0o644)

            parsed = tool.parse_nvpc(out)
            self.assertEqual(parsed.key.raw, k.raw)
            objs = tool.parse_mesa_objects(parsed.vk_payload)
            self.assertEqual(len(objs), 3)
            self.assertEqual(tool.main(["inspect", str(out)]), 0)

    def test_refuses_cross_gpu_mix(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nvpc-tool-test-") as td:
            d = Path(td)
            mtl = d / "mtl.nvpc"
            bmg = d / "bmg.nvpc"
            out = d / "seed.nvpc"
            mtl.write_bytes(make_mesa_nvpc(make_key(0x7D55), [(b"k1", b"x" * 24)]))
            bmg.write_bytes(make_mesa_nvpc(make_key(0xE20B), [(b"k2", b"y" * 24)]))

            rc = tool.main(["merge", "-o", str(out), str(mtl), str(bmg)])
            self.assertNotEqual(rc, 0)
            self.assertFalse(out.exists())

            rc_mtl = tool.main(["merge", "-o", str(out), "--device", "0x7d55", str(mtl), str(bmg)])
            self.assertEqual(rc_mtl, 0)
            self.assertEqual(tool.parse_nvpc(out).key.device, 0x7D55)


if __name__ == "__main__":
    unittest.main()
