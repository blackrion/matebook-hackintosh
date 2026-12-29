#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Discover once, then isolate each module in a fresh Python process."""
import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
SUITES = ("matebook14-native/tests", "native-platform", "native-kext/tests", "scripts")


def cases(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from cases(item)
        else:
            yield item


class Result(unittest.TextTestResult):
    passed = 0

    def addSuccess(self, test):
        self.passed += 1
        super().addSuccess(test)


def worker(module, output):
    suite = unittest.defaultTestLoader.loadTestsFromName(module)
    ids = [case.id() for case in cases(suite)]
    log = io.StringIO()
    result = unittest.TextTestRunner(stream=log, resultclass=Result).run(suite)
    if not result.wasSuccessful():
        print(log.getvalue(), file=sys.stderr)
    counts = dict(passed=result.passed, total=result.testsRun, skipped=len(result.skipped),
                  failed=len(result.failures), errors=len(result.errors),
                  xfail=len(result.expectedFailures), xpass=len(result.unexpectedSuccesses))
    output.write_text(json.dumps([ids, counts, [(test.id(), reason) for test, reason in result.skipped]]))
    return int(not result.wasSuccessful())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", "--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("-s", "--start-directory", type=Path, help="restrict discovery to one test directory")
    parser.add_argument("--worker", nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("jobs must be positive")
    if args.worker:
        sys.path.insert(0, str(args.start_directory.resolve()))
        return worker(args.worker[0], Path(args.worker[1]))
    start = time.monotonic()
    modules = defaultdict(list)
    directories = [args.start_directory.resolve()] if args.start_directory else [ROOT/s for s in SUITES]
    for directory in directories:
        loader = unittest.TestLoader()
        suite = loader.discover(str(directory))
        if loader.errors or not suite.countTestCases():
            print(*loader.errors or [f"No tests discovered in {directory}"], file=sys.stderr)
            return 1
        if not args.start_directory:
            print(f"{directory.relative_to(ROOT)}: {suite.countTestCases()} tests", flush=True)
        for test in cases(suite):
            modules[directory, type(test).__module__].append(test.id())
    if not args.start_directory:
        from gen_native_cdb import DB, generate
        if not DB.exists():
            generate()

    def run(module):
        directory, name = module
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)/"result.json"
            env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
            for key in ("HACKTION_PROBE_CACHE", "HACKTION_TEST_CACHE", "CLANG_MODULE_CACHE_PATH"):
                env.setdefault(key, str(Path(tmp)/key))
            proc = subprocess.run([sys.executable, "-B", __file__, "-s", str(directory),
                                   "--worker", name, str(output)], capture_output=True,
                                  text=True, errors="replace", env=env)
            return proc, output.read_text() if output.is_file() else ""

    totals = Counter()
    bad = False
    order = sorted(modules, key=lambda name: -len(modules[name]))
    with ThreadPoolExecutor(args.jobs) as pool:
        for module, (proc, payload) in zip(order, pool.map(run, order)):
            try:
                ids, counts, skipped = json.loads(payload)
                for name, reason in skipped:
                    print(f"SKIP {name}: {reason}")
                totals.update(counts)
                mismatch = ids != modules[module] or counts["total"] != len(ids)
            except (ValueError, IndexError, KeyError, TypeError):
                mismatch = True
            if proc.returncode or mismatch:
                bad = True
                print(module, "incomplete or different discovery" if mismatch else "failed",
                      proc.stderr, proc.stdout, file=sys.stderr)
    print(f"discovered={sum(map(len, modules.values()))}",
          *(f"{k}={totals[k]}" for k in ("total", "passed", "skipped", "failed", "errors", "xfail", "xpass")),
          f"elapsed={time.monotonic()-start:.3f}s")
    return int(bad)


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    sys.exit(main())
