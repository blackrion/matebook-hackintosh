"""Offline verification and isolated host test orchestration."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
from typing import Any

from .host_tests import REQUIRED_XE_TESTS, default_test_cache_dir, discover_host_tests, run_host_test_cached
from .paths import INTELXE_REPO, NATIVE_REPO


def cmd_check(args: argparse.Namespace) -> int:
    scope = getattr(args, "scope", "all")
    failures = 0
    tasks: list[tuple[str, Any]] = []

    def _run_step(label: str, cmd: list[str], cwd: Path) -> tuple[str, int, str]:
        cp = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True, errors="replace")
        out = (cp.stdout or "") + (("\n" + cp.stderr) if cp.stderr else "")
        return label, cp.returncode, out.strip()

    if scope in ("all", "native"):
        tasks.append((
            "matebook14-native: offline verify.py",
            lambda: _run_step(
                "matebook14-native: offline verify.py",
                [sys.executable, "-B", "tools/verify.py"],
                NATIVE_REPO,
            ),
        ))
    if scope in ("all", "xe"):
        tasks.append((
            "intelxe-mtl: git diff --check",
            lambda: _run_step("intelxe-mtl: git diff --check", ["git", "diff", "--check", "--", "."], INTELXE_REPO),
        ))
        tasks.append((
            "intelxe-mtl: test_xe_mtl.sh",
            lambda: _run_step("intelxe-mtl: test_xe_mtl.sh", ["bash", "tools/mtl/test_xe_mtl.sh"], INTELXE_REPO),
        ))

        def _run_host_test(spec, cache_dir: Path) -> tuple[str, int, str]:
            label = f"intelxe-mtl required host test: {spec.name}"
            res = run_host_test_cached(spec, cache_dir)
            out = res["output"] or ("cached OK" if res["cache_hit"] else "OK")
            return label, res["rc"], out

        cache_dir = default_test_cache_dir()
        specs_by_src = {
            s.source: s for s in discover_host_tests() if s.repo_root == INTELXE_REPO
        }
        for rel in REQUIRED_XE_TESTS:
            spec = specs_by_src.get(rel)
            if spec is None:
                tasks.append((
                    f"intelxe-mtl required host test: {Path(rel).stem}",
                    lambda r=rel: (f"intelxe-mtl required host test: {Path(r).stem}", 1, f"missing required test: {r}"),
                ))
            else:
                tasks.append((
                    f"intelxe-mtl required host test: {spec.name}",
                    lambda sp=spec, cd=cache_dir: _run_host_test(sp, cd),
                ))

    workers = max(1, min(len(tasks), os.cpu_count() or 6))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futs = [pool.submit(fn) for _, fn in tasks]
        for fut in futs:
            label, rc, out = fut.result()
            if rc != 0:
                print(f"\nFAIL: [{label}] (rc={rc})", file=sys.stderr)
                if out:
                    print(out, file=sys.stderr)
                failures += 1
            else:
                summary = out.splitlines()[-1] if out else "OK"
                print(f"PASS: [{label}] — {summary}")

    if failures:
        print(f"\nFAILED: {failures} check step(s) failed.", file=sys.stderr)
        return 1
    print(f"\nPASS: all offline checks and unit tests succeeded (scope={scope}).")
    return 0
