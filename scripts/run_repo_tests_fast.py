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
    output.write_text(json.dumps([ids, counts]))
    return int(not result.wasSuccessful())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", "--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("-s", "--start-directory", type=Path, default=ROOT/"matebook14-native/tests")
    parser.add_argument("--worker", nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("jobs must be positive")
    directory = args.start_directory.resolve()
    if args.worker:
        sys.path.insert(0, str(directory))
        return worker(args.worker[0], Path(args.worker[1]))
    start = time.monotonic()
    modules = defaultdict(list)
    loader = unittest.TestLoader()
    for test in cases(loader.discover(str(directory))):
        modules[type(test).__module__].append(test.id())
    if loader.errors or not modules:
        print(*loader.errors or ["No tests discovered"], file=sys.stderr)
        return 1

    def run(module):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)/"result.json"
            env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
            for key in ("HACKTION_PROBE_CACHE", "HACKTION_TEST_CACHE", "CLANG_MODULE_CACHE_PATH"):
                env.setdefault(key, str(Path(tmp)/key))
            proc = subprocess.run([sys.executable, "-B", __file__, "-s", str(directory),
                                   "--worker", module, str(output)], capture_output=True,
                                  text=True, errors="replace", env=env)
            return proc, output.read_text() if output.is_file() else ""

    totals = Counter()
    bad = False
    order = sorted(modules, key=lambda name: -len(modules[name]))
    with ThreadPoolExecutor(args.jobs) as pool:
        for module, (proc, payload) in zip(order, pool.map(run, order)):
            try:
                ids, counts = json.loads(payload)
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
