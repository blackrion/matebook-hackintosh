import importlib.util
import contextlib
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch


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

    def test_translator_matches_formatless_image_and_sparse_modes(self):
        translator = Mock()
        for suffix, caps in (('-u2', 7), ('-u2-sr', 15), ('-u2-sr-st2', 31)):
            pack.configure_translator(translator, suffix)
            translator.nvmtl_translate_set_caps.assert_called_with(caps)
            self.assertIsNone(translator.nvmtl_translate_set_caps.restype)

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


class DesktopCorpusTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = self.base / 'System/Library'
        self.blob = pack.AIR + struct.pack('<IIII', 0, 20, 4, 0) + b'test'

    def put(self, rel, data=None):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(self.blob if data is None else data)
        return path

    def test_preset_canonical_coverage_and_missing_frameworks(self):
        first = self.put(pack.DESKTOP[0])
        other = self.put('Frameworks/WebKit.framework/Versions/A/Resources/default.metallib', b'WK' + self.blob)
        nested = self.put('Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSImage.framework/Resources/default.metallib',
                          b'MPS' + self.blob)
        self.put('Frameworks/CoreImage.framework/Resources/ci_uberwrapper_bin.metallib')
        self.put('Frameworks/Unrelated.framework/Resources/default.metallib')
        alias = self.root / 'Frameworks/Metal.framework/alias.metallib'
        alias.parent.mkdir(parents=True)
        alias.symlink_to(first)
        paths, _, _ = pack.corpus('desktop', [], self.root)
        self.assertEqual(paths, [first.resolve()])
        paths, explicit, report = pack.corpus('desktop-full', [other, first, other], self.root)
        self.assertEqual(paths, sorted([first.resolve(), other.resolve(), nested.resolve()]))
        self.assertEqual(explicit, {first.resolve(), other.resolve()})
        self.assertEqual(report['binary_archives'], ['Frameworks/CoreImage.framework/Resources/ci_uberwrapper_bin.metallib'])
        self.assertIn('Frameworks/Vision.framework', report['missing'])
        self.assertNotIn('Frameworks/WebKit.framework', report['missing'])

    def test_desktop_app_bundles_and_present_but_empty_frameworks(self):
        trees = ('Frameworks/AppKit.framework', 'PrivateFrameworks/ControlCenter.framework',
                 'CoreServices/Dock.app', 'CoreServices/Finder.app', 'CoreServices/ControlCenter.app')
        files = [self.put(tree + '/Contents/Resources/nested/default.metallib') for tree in trees]
        (self.root / 'PrivateFrameworks/FinderKit.framework').mkdir()
        paths, _, report = pack.corpus('desktop-full', [], self.root)
        self.assertEqual(paths, sorted(p.resolve() for p in files))
        self.assertIn('PrivateFrameworks/FinderKit.framework', report['no_metallibs'])
        self.assertNotIn('PrivateFrameworks/FinderKit.framework', report['missing'])

    def test_preset_escape_and_empty_inputs(self):
        with self.assertRaisesRegex(ValueError, 'no input'):
            pack.corpus('desktop', [], self.root)
        outside = self.base / 'elsewhere.metallib'
        outside.write_bytes(self.blob)
        link = self.root / pack.DESKTOP[0]
        link.parent.mkdir(parents=True)
        link.symlink_to(outside)
        with self.assertRaisesRegex(ValueError, 'escapes'):
            pack.corpus('desktop-full', [], self.root)
        with self.assertRaisesRegex(ValueError, 'not a regular file'):
            pack.corpus(None, [self.root / 'absent'], self.root)

    def test_explicit_vs_optional_and_content_dedup(self):
        a = self.put(pack.DESKTOP[0])
        b = self.put(pack.DESKTOP[1])
        c = self.put(pack.DESKTOP[2], b'binary only')
        paths, explicit, audit = pack.corpus('desktop', [], self.root)
        runtime = FakeRuntime()
        libs, entries = pack.build_inputs(runtime, paths, explicit, audit)
        self.assertEqual((len(libs), len(entries)), (1, 1))
        self.assertEqual(a.read_bytes(), b.read_bytes())
        self.assertEqual(audit['no_entries'], [str(c.resolve())])
        self.assertEqual(audit['deferred_reasons'], {})
        self.assertEqual(runtime.calls.count('decode'), 1)
        with self.assertRaisesRegex(ValueError, 'no indexable'):
            pack.build_inputs(runtime, paths, {c.resolve()}, {})

    def test_deferred_reasons_deduplicate_by_air(self):
        cases = [('!"air.imageblock", !"implicit"', 'implicit_tile'),
                 ('@air.dyld_lib_table', 'link'), ('air.simdgroup_matrix_8x8', 'matrix_unroll'),
                 ('!"air.constant"', 'by_value'), ('', 'imageblock')]
        for marker, expected in cases:
            with self.subTest(reason=expected):
                runtime = FakeRuntime()
                runtime.decode = lambda blob: (LL + marker, 0)
                runtime.call = lambda *args: (_ for _ in ()).throw(RuntimeError('imageblock cell coordinate'))
                audit, cache, entries = [], {}, {}
                for prefix in (b'one', b'two'):
                    pack.scan(prefix + self.blob, runtime, cache, entries, audit)
                self.assertEqual(len(audit), 1)
                self.assertEqual(audit[0]['reason'], expected)
                self.assertEqual(audit[0]['air_sha256'], pack.sha(self.blob).hex())
                self.assertFalse(next(iter(entries.values()))[1] & pack.COMPLETE)

    def test_argument_metadata_is_closed_bounded_and_optional(self):
        entries = {}
        rec = pack.scan(self.blob, FakeRuntime(), {}, entries, pack_args=True)
        text = rec['arg_meta']['work']
        self.assertIn('!4 = !{i32 0, !"air.thread_position_in_grid"}', text)
        self.assertNotIn('declare void', text)
        self.assertNotIn('MTL_FC_INIT', text)
        self.assertNotIn('arg_meta', pack.scan(self.blob, FakeRuntime(), {}, {}))
        libs = {pack.sha(self.blob): rec}
        self.assertEqual(pack.verify(pack.archive(libs, entries, 'tag'))['complete_count'], 1)
        for bad in (text.replace('!3 = !{!4}', '!3 = !{!999}'), text + 'define void @extra() {}',
                    'x' * (pack.MAX_ARGUMENT_METADATA + 1)):
            rec['arg_meta']['work'] = bad
            with self.assertRaisesRegex(ValueError, 'argument metadata'):
                pack.verify(pack.archive(libs, entries, 'tag'))
        name, stage, nodes, row, *_ = pack.metadata(LL)
        nodes['4'] = '!3'
        self.assertIsNotNone(pack.argument_metadata(name, stage, nodes, row))
        nodes['4'] = '!2147483648'
        self.assertIsNone(pack.argument_metadata(name, stage, nodes, row))
        nodes['4'] = 'a' * pack.MAX_ARGUMENT_METADATA
        self.assertIsNone(pack.argument_metadata(name, stage, nodes, row))

    def test_reject_truncation_overflow_and_out_of_range_flags(self):
        for bad in (pack.AIR, self.blob[:-1], pack.AIR + struct.pack('<IIII', 0, 19, 1, 0),
                    pack.AIR + struct.pack('<IIII', 0, 20, 0xffffffff, 0)):
            with self.subTest(size=len(bad)), self.assertRaises(ValueError):
                pack.scan(self.blob + bad, FakeRuntime(), {}, {})
        with self.assertRaisesRegex(ValueError, 'bitcode range'):
            pack.Runtime.__new__(pack.Runtime).decode(self.blob)
        path = self.put(pack.DESKTOP[0])
        with self.assertRaisesRegex(ValueError, 'invalid size'):
            pack.read_bounded(path, len(self.blob) - 1)
        with self.assertRaisesRegex(ValueError, 'archive tables'):
            pack.archive({}, {}, 'tag')
        with patch.object(pack, 'LIMIT', 300), self.assertRaisesRegex(ValueError, 'exceeds'):
            pack.build_inputs(FakeRuntime(), [path], set(), {})

    def test_cli_reproducibility_and_output_collision(self):
        a = self.put(pack.DESKTOP[0])
        b = self.put('Frameworks/Vision.framework/Resources/default.metallib', b'vision' + self.blob)
        plugin = self.base / 'driver.bundle'
        dll = plugin / 'Contents/MacOS/libnvmtl_translate.dylib'
        dll.parent.mkdir(parents=True)
        dll.write_bytes(b'translator')
        output = self.base / 'seed.spvpack'
        manifest = self.base / 'manifest.json'
        report = self.base / 'report.json'
        args = ['tool', 'build', '--plugin', str(plugin), '--preset', 'desktop-full',
                '--system-library', str(self.root), '--mode-suffixes', '-u2', '--output', str(output),
                '--manifest-out', str(manifest), '--report-out', str(report)]
        runs = []
        for files in ((a, b), (b, a)):
            with patch.object(pack, 'Runtime', return_value=FakeRuntime()), contextlib.redirect_stdout(io.StringIO()), \
                    patch.object(pack.sys, 'argv', args + ['--metallib', str(files[0]), '--metallib', str(files[1])]):
                pack.main()
            runs.append([f.read_bytes() for f in (output, manifest, report)])
        self.assertEqual(runs[0], runs[1])
        self.assertEqual(json.loads(runs[0][1])['spvpack_sha256'], pack.sha(runs[0][0]).hex())
        self.assertEqual(pack.verify(runs[0][0])['lib_count'], 2)
        self.assertEqual(len(json.loads(runs[0][2])['inputs']), 2)
        with patch.object(pack.sys, 'argv', args + ['--output', str(a)]), self.assertRaisesRegex(ValueError, 'overlap'):
            pack.main()
        self.assertEqual(a.read_bytes(), self.blob)


class ProfileTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.plugin = self.root / 'NVMTLDriver.bundle'
        dll = self.plugin / 'Contents/MacOS/libnvmtl_translate.dylib'
        dll.parent.mkdir(parents=True)
        dll.write_bytes(b'translator')
        self.tag = 'sha256-' + pack.sha(dll.read_bytes()).hex() + '-u2'
        self.source = self.root / 'full.spvpack'
        self.out = self.root / 'profile.spvpack'
        self.manifest = self.root / 'manifest.json'
        self.cache = self.root / 'spv'
        self.cache.mkdir()
        self.lib = pack.sha(b'lib')
        libs = {self.lib: dict(v=1, length=123, blobs=[[0, 'work', 'kernel']], externs=[])}
        spv = pack.SPV + bytes(16)
        rec = (True, pack.COMPLETE | pack.GRID | pack.REFL, 0, 0, spv, b'{"entry_point":"work"}', b'')
        self.entries = {(pack.sha(b'air'), 3): rec, (pack.sha(b'other'), 3): rec}
        self.source.write_bytes(pack.archive(libs, self.entries, self.tag))
        self.keep = self.root / 'compact.spvpack'
        self.keep.write_bytes(pack.archive(libs, dict(list(self.entries.items())[:1]), self.tag))
        self.index = self.name('packfc1')
        self.module = self.name('fcspec5')
        self.refl = self.name('refl1')
        self.variant = self.name('variant1')
        self.write_index()
        self.write(self.module, spv)
        self.write(self.variant, spv)
        self.write(self.refl, b'{"entry_point":"work","bindings":[1]}')

    def name(self, stage):
        return f'{pack.sha(stage.encode()).hex()}.{stage}.{self.tag}.c3.spv'

    def write(self, name, payload):
        h = 1469598103934665603
        for b in payload:
            h = (h ^ b) * 1099511628211 % (1 << 64)
        (self.cache / name).write_bytes(payload + struct.pack('<4sIQ', b'VCF1', len(payload), h))

    def write_index(self, **changes):
        row = dict(key=self.index, spec=True, module=self.module, refl=self.refl)
        row.update(changes)
        self.write(self.index, pack.encode(row))

    def run_profile(self, *extra):
        args = ['tool', 'profile', self.source, '--plugin', self.plugin, '--spvcache', self.cache,
                '--retain-from', self.keep, '--output', self.out, '--manifest-out', self.manifest, *extra]
        with patch.object(pack.sys, 'argv', list(map(str, args))), contextlib.redirect_stdout(io.StringIO()):
            pack.main()
        return self.out.read_bytes(), json.loads(self.manifest.read_bytes())

    def test_exact_selection_dedup_and_reproducibility(self):
        hints = self.root / 'air'
        hints.mkdir()
        (hints / ('lk1-' + 'a' * 24 + '.bin')).write_bytes(
            pack.LK1.pack(b'NVLK1', 1, 2, 123, 3, 4, 5, 6, bytes(32), self.lib))
        (hints / 'ignored.ll').write_bytes(b'private AIR')
        result = self.run_profile('--libkeys', hints)
        image, info = result
        self.assertEqual(result, self.run_profile('--spvcache', self.cache, '--libkeys', hints))
        self.assertEqual(info['spvpack_sha256'], pack.sha(image).hex())
        self.assertEqual(info['profile_count'], 5)
        self.assertEqual((info['specializations'], info['library_hints']), (1, 1))
        self.assertEqual(pack.verify(image, self.tag)['entry_count'], 1)
        self.assertNotIn(b'private AIR', image)
        self.assertEqual(pack.ENTRY.unpack_from(image, pack.HEADER.size + pack.LIB.size)[:2],
                         (pack.sha(b'air'), 3))
        self.assertNotEqual(pack.cache_key(self.module, 'fcspec5', self.tag),
                            pack.cache_key(self.variant, 'variant1', self.tag))

    def test_reject_torn_stale_mismatched_or_missing_dependencies(self):
        prior = self.run_profile()
        for change in (dict(spec=False), dict(key=self.variant), dict(module='../' + self.module),
                       dict(refl=self.refl.replace('-u2', '-u2-sr'))):
            self.write_index(**change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.run_profile()
        self.write_index()
        module = self.cache / self.module
        data = module.read_bytes()
        for damaged in (data[:-1], b'!' + data[1:], data[:-16]):
            module.write_bytes(damaged)
            with self.assertRaisesRegex(ValueError, 'cache'):
                self.run_profile()
        module.unlink()
        with self.assertRaisesRegex(ValueError, 'regular file'):
            self.run_profile()
        module.symlink_to(self.cache / self.variant)
        with self.assertRaisesRegex(ValueError, 'link'):
            self.run_profile()
        self.assertEqual(self.out.read_bytes(), prior[0])

    def test_reject_bad_payload_or_output_alias(self):
        with self.assertRaisesRegex(ValueError, 'overlap'):
            self.run_profile('--output', self.cache / self.index)
        self.write(self.variant, b'not a shader')
        with self.assertRaisesRegex(ValueError, 'SPIR-V'):
            self.run_profile()
        self.write(self.variant, pack.SPV + bytes(16))
        self.write(self.refl, b'[]')
        with self.assertRaisesRegex(ValueError, 'reflection'):
            self.run_profile()
        self.assertFalse(self.out.exists())

    def test_reject_resealed_profile_table_corruption(self):
        image, _ = self.run_profile()
        start = pack.HEADER.size + pack.LIB.size + pack.ENTRY.size
        for offset, new in ((start, image[start+pack.CACHE.size:start+pack.CACHE.size+32]),
                            (start+32, b'\xff'*8), (start+44, b'\xff'*4)):
            bad = bytearray(image)
            bad[offset:offset+len(new)] = new
            bad[pack.HEADER.size-32:pack.HEADER.size] = pack.sha(bad[pack.HEADER.size:])
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                pack.verify(bad, self.tag)


if __name__ == '__main__':
    unittest.main()
