import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("references", ROOT / "tools/references.py")
refs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(refs)


class References(unittest.TestCase):
    def test_scope_lines_and_limit(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            root = base / "platform"
            root.mkdir()
            (base / "hacktion").write_text("a.b\n")
            (base / "fastbuild").write_text("axb\na.b\n")
            outside = base / "outside"
            outside.mkdir()
            (outside / "secret.h").write_text("a.b\n")
            (root / "link").symlink_to(outside)
            (root / "link.h").symlink_to(outside / "secret.h")
            (root / "binary.h").write_bytes(b"a.b\0")
            (root / "source.dsl").write_text("abc\na.b\n")
            expected = [f"{base}/hacktion:1: a.b", f"{base}/fastbuild:2: a.b",
                        f"{root}/source.dsl:2: a.b"]
            for limit in (2, 10):
                self.assertEqual(list(refs.matches(refs.platform_files(root), b"a.b", limit)),
                                 expected[:limit])

    def test_exact_build_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            kits = Path(tmp)
            (kits / "KDK_26_25G342a.kdk").mkdir()
            self.assertEqual(refs.symbols("25G342", kits), [])
            kit = kits / "KDK_26_25G342.kdk"
            dwarf = kit / "System/Library/Kernels/kernel.dSYM/Contents/Resources/DWARF/kernel"
            dwarf.parent.mkdir(parents=True)
            dwarf.touch()
            self.assertEqual(refs.symbols("25G342", kits),
                             [dict(kdk=str(kit), kernel=None, dwarf=str(dwarf))])
            self.assertEqual(refs.symbols(None, kits), [])

    def test_compilation_units(self):
        rows = list(refs.compdb(ROOT, Path("/SDK path"), "clang", "clang++"))
        host = ROOT / "drivers/FLMHPlatform/tests/test_flmh_platform.cpp"
        expected = set((ROOT / "tools").glob("*/*.[cm]")) | {host}
        self.assertCountEqual([Path(r["file"]) for r in rows], expected)
        for row in rows:
            src, args = Path(row["file"]), row["arguments"]
            self.assertTrue(src.is_file())
            self.assertEqual(args[1:3], ["-isysroot", "/SDK path"])
            self.assertEqual(args[-2:], ["-c", str(src)])
            self.assertNotIn("-framework", args)
            self.assertEqual("-fobjc-arc" in args, src.suffix == ".m")
            if src == host:
                self.assertEqual(Path(row["directory"]), host.parents[1])
                self.assertIn("-std=c++17", args)
                self.assertIn("-I.", args)
            else:
                self.assertIn("-fblocks", args)


if __name__ == "__main__":
    unittest.main()
