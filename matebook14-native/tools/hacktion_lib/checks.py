"""Offline verification and isolated host test orchestration."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import Any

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

    # Mandatory host regression tests compiled & executed in parallel in an isolated temp dir.
    with tempfile.TemporaryDirectory(prefix="hacktion-xe-tests.") as tmp:
        tmp_dir = Path(tmp)
        required_host_tests: list[tuple[str, Path, list[str]]] = [
            (
                "mem_query_test",
                INTELXE_REPO / "kernel/IntelXe/tests/mem_query_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXe", "kernel/IntelXe/tests/mem_query_test.cpp",
                 "kernel/IntelXe/xe_platform.cpp", "-o", str(tmp_dir / "mem_query_test")],
            ),
            (
                "timing_check_test",
                INTELXE_REPO / "kernel/IntelXeFB/tests/timing_check_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXeFB", "kernel/IntelXeFB/tests/timing_check_test.cpp",
                 "-o", str(tmp_dir / "timing_check_test")],
            ),
            (
                "mtl_tile4_dpt_test",
                INTELXE_REPO / "kernel/IntelXe/tests/mtl_tile4_dpt_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXeFB", "kernel/IntelXe/tests/mtl_tile4_dpt_test.cpp",
                 "-o", str(tmp_dir / "mtl_tile4_dpt_test")],
            ),
            (
                "bcs_gen125_test",
                INTELXE_REPO / "kernel/IntelXe/tests/bcs_gen125_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXe", "kernel/IntelXe/tests/bcs_gen125_test.cpp",
                 "-o", str(tmp_dir / "bcs_gen125_test")],
            ),
            (
                "slpcboost_test",
                INTELXE_REPO / "kernel/IntelXe/tests/slpcboost_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXe", "kernel/IntelXe/tests/slpcboost_test.cpp",
                 "-o", str(tmp_dir / "slpcboost_test")],
            ),
            (
                "dispboost_test",
                INTELXE_REPO / "kernel/IntelXe/tests/dispboost_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXe", "kernel/IntelXe/tests/dispboost_test.cpp",
                 "-o", str(tmp_dir / "dispboost_test")],
            ),
            (
                "nmx_present_stats_test",
                INTELXE_REPO / "nullmoth/kexts/NVRM/accel/tests/nmx_present_stats_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Inullmoth/kexts/NVRM/accel",
                 "nullmoth/kexts/NVRM/accel/tests/nmx_present_stats_test.cpp",
                 "-o", str(tmp_dir / "nmx_present_stats_test")],
            ),
            (
                "phase_test",
                INTELXE_REPO / "kernel/IntelXeFB/tests/phase_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXeFB", "kernel/IntelXeFB/tests/phase_test.cpp",
                 "-o", str(tmp_dir / "phase_test")],
            ),
            (
                "frame_trace_test",
                INTELXE_REPO / "kernel/IntelXeFB/tests/frame_trace_test.cpp",
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-Ikernel/IntelXeFB", "kernel/IntelXeFB/tests/frame_trace_test.cpp",
                 "-o", str(tmp_dir / "frame_trace_test")],
            ),
            (
                "scanout_tile4_test",
                INTELXE_REPO / "nullmoth/plugin/tests/scanout_tile4_test.m",
                ["clang", "-fobjc-arc", "-Wall", "-Wextra", "-Werror",
                 "-isystem", "nullmoth/plugin", "-isystem", "external/Vulkan-Headers/include",
                 "nullmoth/plugin/tests/scanout_tile4_test.m",
                 "-framework", "Foundation", "-framework", "Metal", "-framework", "IOSurface",
                 "-framework", "IOKit", "-framework", "CoreFoundation",
                 "-o", str(tmp_dir / "scanout_tile4_test")],
            ),
        ]

        def _run_host_test(name: str, src_path: Path, build_cmd: list[str]) -> tuple[str, int, str]:
            label = f"intelxe-mtl required host test: {name}"
            if not src_path.is_file():
                return label, 1, f"missing required host test source: {src_path}"
            cp = subprocess.run(build_cmd, cwd=str(INTELXE_REPO), capture_output=True, text=True, errors="replace")
            out = (cp.stdout or "") + (("\n" + cp.stderr) if cp.stderr else "")
            if cp.returncode != 0:
                return label, cp.returncode, out.strip()
            cp2 = subprocess.run([str(tmp_dir / name)], cwd=str(INTELXE_REPO), capture_output=True, text=True, errors="replace")
            out2 = (cp2.stdout or "") + (("\n" + cp2.stderr) if cp2.stderr else "")
            return label, cp2.returncode, (out + "\n" + out2).strip()

        if scope in ("all", "xe"):
            for name, src_path, build_cmd in required_host_tests:
                tasks.append((
                    f"intelxe-mtl required host test: {name}",
                    lambda n=name, s=src_path, c=build_cmd: _run_host_test(n, s, c),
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
