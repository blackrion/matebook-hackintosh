#!/usr/bin/env python3
"""Unit tests for intelxe-mtl/tools/nvpc_seed_tool.py."""
from __future__ import annotations

import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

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
    objs = [tool.MesaCacheObject(0xFFFFFFFF, hashlib.sha256(k).digest(), v) for k, v in items]
    vk_blob, n = tool.serialize_mesa_cache(vk_hdr, objs, tool.NVPC_MAX)
    assert n == len(objs)
    return tool.pack_nvpc(key, vk_blob)


class NvpcSeedToolTest(unittest.TestCase):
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

            rc = tool.main(["merge", "-o", str(out), str(f1), str(f2), str(corrupt)])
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
