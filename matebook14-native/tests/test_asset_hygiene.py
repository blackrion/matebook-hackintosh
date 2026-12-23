"""Offline checks for the monorepo's patch inventory and shared IR vectors."""
from collections import Counter, defaultdict
from pathlib import Path
import os
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
LEDGER = ROOT / "matebook14-native/docs/debt-ledger.md"
XE = ROOT / "intelxe-mtl"


class AssetHygiene(unittest.TestCase):
    def test_patch_queue(self):
        # Include pending additions and omit working-tree deletions before staging.
        raw = subprocess.check_output(
            ["git", "ls-files", "-co", "--exclude-standard", "-z", "--", "*.patch"],
            cwd=ROOT,
        )
        groups = defaultdict(list)
        counts = Counter()
        for name in set(os.fsdecode(raw).split("\0")) - {""}:
            path = ROOT / name
            if path.exists():
                groups[path.read_bytes()].append(name)
                counts[path.parent] += 1
        self.assertFalse([sorted(v) for v in groups.values() if len(v) > 1],
                         "Duplicate patches must have a single canonical copy")
        rows = re.findall(r"^\| \[[^]]+\]\(([^)]+)\) \| (\d+) \|",
                          LEDGER.read_text(), re.M)
        inventory = {(LEDGER.parent / path).resolve(): int(n) for path, n in rows}
        self.assertTrue(inventory)
        self.assertEqual(len(inventory), len(rows))
        self.assertEqual(dict(counts), inventory)

    def test_ir_pairs(self):
        translator = XE / "nullmoth/translator/translator"
        plugin = XE / "user/tests/plugin"
        for suffix in ("explicit", "f32", "light", "misc", "ms", "tg"):
            name = f"tile_{suffix}.ll"
            other = "t_misc.ll" if suffix == "misc" else name
            with self.subTest(tile=name):
                self.assertEqual((translator / "src/testdata" / name).read_bytes(),
                                 (plugin / "tile" / other).read_bytes())
        for name in ("apply", "col_green", "col_red", "fs_tab", "op_add", "op_mul", "op_neg"):
            with self.subTest(link=name):
                fixture = translator / "tests/fixtures/runtime_table" / f"{name}.ll"
                self.assertEqual(fixture.read_bytes(), (plugin / "link" / f"{name}.ll").read_bytes())

    def test_ledger_links(self):
        links = re.findall(r"\[[^]]+\]\(([^)]+)\)", LEDGER.read_text())
        self.assertTrue(links)
        for link in links:
            with self.subTest(link=link):
                target = (LEDGER.parent / link).resolve()
                self.assertIn(ROOT, target.parents)
                self.assertTrue(target.exists(), link)


if __name__ == "__main__":
    unittest.main()
