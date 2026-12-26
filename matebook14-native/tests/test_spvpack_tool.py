import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[2] / 'intelxe-mtl/user/tools/spvpack_tool.py'
spec = importlib.util.spec_from_file_location('spvpack_tool', TOOL)
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)

LL = '''define void @work() {
}
declare void @helper()
declare void @air.ignore()
!air.kernel = !{!1}
!1 = !{ptr @work, !2, !3, !5}
!2 = !{}
!3 = !{!4}
!4 = !{i32 0, !"air.thread_position_in_grid"}
!5 = !{!"air.max_work_group_size", i32 256}
!6 = !{ptr @x.MTL_FC_INIT_0, !"bool", !"toggle", i32 7, i1 true}
'''


class FakeRuntime:
    def __init__(self):
        self.calls = []

    def decode(self, blob):
        self.calls.append('decode')
        return LL, 128

    def call(self, name, ll, stage):
        self.calls.append(name)
        return pack.SPV + bytes(16) if name == 'nvmtl_translate' else b'{"bindings":[]}'


class PackTests(unittest.TestCase):
    def setUp(self):
        self.rt = FakeRuntime()
        self.libs, self.entries, cache = {}, {}, {}
        blob = pack.AIR + struct.pack('<IIII', 0, 20, 4, 0) + b'test'
        for prefix in (b'MTLB', b'MTLB padded'):
            data = prefix + blob
            self.libs[pack.sha(data)] = pack.scan(data, self.rt, cache, self.entries)
        self.image = pack.archive(self.libs, self.entries, 'tag', pack.sha(b'nvpc'))

    def test_round_trip_and_dedup(self):
        self.assertEqual(self.rt.calls, ['decode', 'nvmtl_translate', 'nvmtl_reflect'])
        info = pack.verify(self.image, 'tag')
        self.assertEqual((info['lib_count'], info['complete_count'], info['deferred_count']), (2, 1, 0))
        self.assertEqual(info['nvpc_manifest_sha256'], pack.sha(b'nvpc').hex())
        self.assertEqual(self.image, pack.archive(dict(reversed(list(self.libs.items()))),
                                                self.entries, 'tag', pack.sha(b'nvpc')))
        for rec in self.libs.values():
            self.assertEqual(rec['externs'], ['helper'])
            self.assertEqual(rec['blobs'][0][1:], ['work', 'kernel'])
        grid, _, maximum, static, _, _, fc = next(iter(self.entries.values()))
        self.assertEqual((grid, maximum, static), (True, 256, 128))
        self.assertEqual(json.loads(fc), [dict(name='toggle', type='bool', required=True, index=7)])

    def test_defer(self):
        for marker, stage, bit in [('@air.dyld_lib_table', 'kernel', pack.LINK),
                                   ('!"air.imageblock", !"implicit"', 'kernel', pack.TILE),
                                   ('!"air.constant"', 'kernel', pack.BYVAL),
                                   ('', 'object', pack.MESH), ('', 'mesh', pack.MESH)]:
            rt = FakeRuntime()
            result = pack.translate(rt, LL + marker, 0, 'work', stage, {}, '')
            self.assertTrue(result[1] & bit)
            self.assertFalse(result[1] & pack.COMPLETE)
            self.assertFalse(rt.calls)

    def test_visible_and_grid(self):
        visible = LL.replace('air.kernel', 'air.visible')
        self.assertEqual(pack.metadata(visible)[:2], (['work'], 'visible'))
        _, _, nodes, row, *_ = pack.metadata(LL)
        self.assertEqual(pack.workgroup(LL + '@air.wg.barrier', nodes, row), (256, False))

    def test_matrix_unroll_and_icb_refusal_stay_cold(self):
        rt = FakeRuntime()
        entry = pack.translate(rt, LL + '@air.simdgroup_matrix_8x8', 0, 'work', 'kernel', {}, '')
        self.assertFalse(entry[1] & pack.COMPLETE)
        self.assertFalse(rt.calls)

        def refuse(*args):
            raise RuntimeError('unsupported _render_command')

        rt.call = refuse
        entry = pack.translate(rt, LL, 0, 'work', 'kernel', {}, '')
        self.assertFalse(entry[1] & pack.COMPLETE)
        self.assertFalse(entry[4])

    def test_invalid_header_and_digest(self):
        with self.assertRaises(ValueError):
            pack.verify(self.image, 'stale')
        for offset in (0, 8, 12, 16, 24, 32, 40, 48, len(self.image)-1):
            data = bytearray(self.image)
            data[offset] ^= 255
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                pack.verify(data)

    def test_invalid_records_with_correct_digest(self):
        lo = pack.HEADER.size
        eo = lo + 2 * pack.LIB.size
        spv = pack.ENTRY.unpack_from(self.image, eo)[7]
        for off, value in [(lo, self.image[lo+pack.LIB.size:lo+pack.LIB.size+32]),
                           (eo+32, b'\0'), (eo+33, b'\2'), (eo+48, b'\xff'*8),
                           (eo+56, b'\x10'), (eo+64, b'\0'*8), (spv, b'\0')]:
            data = bytearray(self.image)
            data[off:off+len(value)] = value
            data[lo-32:lo] = pack.sha(data[lo:])
            with self.subTest(offset=off), self.assertRaises(ValueError):
                pack.verify(data)

    def test_atomic_output(self):
        with tempfile.TemporaryDirectory() as root:
            dst = Path(root) / 'seed.spvpack'
            dst.write_bytes(b'old')
            with dst.open('rb') as old:
                pack.atomic_write(dst, self.image)
                self.assertEqual(old.read(), b'old')
            self.assertEqual(dst.stat().st_mode & 0o777, 0o644)
            self.assertEqual(dst.read_bytes(), self.image)


if __name__ == '__main__':
    unittest.main()
