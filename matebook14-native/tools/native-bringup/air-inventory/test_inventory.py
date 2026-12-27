"""End-to-end checks against system fixtures. No platform files are copied."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import unittest


class InventoryTest(unittest.TestCase):
    def run_scan(self, path, status=0):
        proc = subprocess.run([sys.executable, '-B', '-Werror',
                               str(Path(__file__).with_name('inventory.py')), str(path)],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, status, proc.stderr)
        self.assertEqual(proc.stderr, '')
        return json.loads(proc.stdout)

    def fixture(self, path, sha):
        path = Path('/System/Library') / path
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != sha:
            self.skipTest('requires matching Tahoe 25G342 fixture')
        report = self.run_scan(path)
        self.assertEqual(report['files'][0]['errors'], {})
        return report['total']

    def test_store_is_not_an_ssa_result(self):
        total = self.fixture('Frameworks/CoreImage.framework/Resources/default.metallib',
                             '6c3f4e298a40cf0c842a90a6047c7ddb5098fde06ff57483a40cf21454dc9132')
        self.assertEqual(total['direct_stages'], {'kernel': 60})
        self.assertEqual(total['opcodes']['34'], 780)
        self.assertEqual(total['call_resolution'], {'air': 774, 'other': 6})

    def test_fat_archives_separate_from_air(self):
        total = self.fixture('Frameworks/QuartzCore.framework/Resources/default.metallib',
                             '923c8abd7fb5c8c4c875736175933e3237a9831ab1bba9b9b6d8c07e32e93d37')
        self.assertEqual(total['direct_stages'], {'vertex': 37, 'fragment': 119, 'kernel': 24})
        self.assertGreater(total['embedded_stages']['fragment'], 0)
        self.assertEqual(sum(total['targets'].values()), 180)

    def test_reject_non_library(self):
        report = self.run_scan(Path(__file__), 1)
        self.assertTrue(report['files'][0]['errors'])
        self.assertNotIn('opcodes', report['total'])


if __name__ == '__main__':
    unittest.main()
