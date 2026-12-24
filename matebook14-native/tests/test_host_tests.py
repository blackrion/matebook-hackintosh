"""Offline unit tests for host_tests discovery, reverse dependency graph, and cached runner."""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

NATIVE = Path(__file__).resolve().parents[1]
ROOT = NATIVE.parent
TOOLS = NATIVE / "tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "perf-suite")]

from hacktion_lib import host_tests as ht


class HostTestsSuite(unittest.TestCase):
    def test_discovery_covers_all_suites_and_categories(self):
        specs = ht.discover_host_tests()
        self.assertGreaterEqual(len(specs), 70)
        suites = {s.suite for s in specs}
        self.assertTrue({"IntelXe", "IntelXeFB", "NVRM", "NVMTLPlugin", "FLMHPlatform"}.issubset(suites))
        categories = {s.category for s in specs}
        self.assertIn("offline", categories)
        self.assertIn("live", categories)
        # Required 10 xe tests + FLMHPlatform must all be discovered.
        xe_req = {s.source for s in specs if s.repo_root == ht.INTELXE_REPO and s.required}
        self.assertEqual(xe_req, set(ht.REQUIRED_XE_TESTS))
        self.assertTrue(any(s.id == "FLMHPlatform/test_flmh_platform" for s in specs))

    def test_reverse_dep_graph_maps_headers_to_tests(self):
        specs = ht.discover_host_tests()
        rev = ht.build_reverse_dep_graph(specs)
        # IntelXeFrameTrace.h must trigger frame_trace_test and present_join_test.
        ft_hits = rev.get("intelxe-mtl/kernel/IntelXeFB/IntelXeFrameTrace.h", set())
        self.assertIn("IntelXeFB/frame_trace_test", ft_hits)
        self.assertIn("IntelXeFB/present_join_test", ft_hits)
        # xe_slpcboost.h must trigger both slpcboost_test and dispboost_test.
        slpc_hits = rev.get("intelxe-mtl/kernel/IntelXe/xe_slpcboost.h", set())
        self.assertIn("IntelXe/slpcboost_test", slpc_hits)
        self.assertIn("IntelXe/dispboost_test", slpc_hits)
        # FLMHPlatform headers must trigger test_flmh_platform.
        flmh_hits = rev.get("matebook14-native/drivers/FLMHPlatform/hwp_math.h", set())
        self.assertIn("FLMHPlatform/test_flmh_platform", flmh_hits)

    def test_select_affected_host_and_python_tests(self):
        specs = ht.discover_host_tests()
        selected = ht.select_affected_host_tests(
            specs, ["intelxe-mtl/kernel/IntelXe/xe_slpcboost.h"], fallback_required=False
        )
        ids = {s.id for s in selected}
        self.assertIn("IntelXe/slpcboost_test", ids)
        self.assertIn("IntelXe/dispboost_test", ids)
        self.assertNotIn("IntelXeFB/frame_trace_test", ids)

        # Cross-module edits where one path matches directly and another relies on suite fallback must keep both.
        mixed = ht.select_affected_host_tests(
            specs,
            ["intelxe-mtl/kernel/IntelXe/xe_slpcboost.h", "intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp"],
            fallback_required=True,
        )
        mixed_ids = {s.id for s in mixed}
        self.assertIn("IntelXe/slpcboost_test", mixed_ids)
        self.assertIn("IntelXeFB/frame_trace_test", mixed_ids)
        self.assertIn("IntelXeFB/timing_check_test", mixed_ids)

        py_selected = ht.select_affected_python_tests(["matebook14-native/tools/hacktion_lib/probes.py"])
        py_names = {p.name for p in py_selected}
        self.assertIn("test_hacktion_cli.py", py_names)
        self.assertIn("test_probe_build.py", py_names)

    def test_cached_compile_invalidation_and_asan_key(self):
        with tempfile.TemporaryDirectory(prefix="wf-host-test-") as tmp:
            work = Path(tmp)
            header = work / "math_hdr.h"
            header.write_text("#define TEST_SUM(a, b) ((a) + (b))\n")
            src = work / "sample_test.cpp"
            src.write_text('#include "math_hdr.h"\n#include <cassert>\nint main() { assert(TEST_SUM(2, 3) == 5); return 0; }\n')
            spec = ht.HostTestSpec(
                id="Synthetic/sample_test",
                name="sample_test",
                suite="Synthetic",
                repo_root=work,
                source="sample_test.cpp",
                include_dirs=(".",),
                compiler="c++",
                flags=("-std=c++17", "-Wall", "-Wextra"),
                category="offline",
            )
            cache = work / "cache"

            # Cold build -> pass, cache_hit=False
            r1 = ht.run_host_test_cached(spec, cache)
            self.assertEqual(r1["status"], "pass", r1)
            self.assertFalse(r1["cache_hit"])

            # Warm rerun -> pass, cache_hit=True (no recompile)
            r2 = ht.run_host_test_cached(spec, cache)
            self.assertEqual(r2["status"], "pass")
            self.assertTrue(r2["cache_hit"])
            self.assertEqual(r2["build_ms"], 0.0)

            # Header edit invalidates cache
            header.write_text("#define TEST_SUM(a, b) ((a) + (b) + 0)\n")
            r3 = ht.run_host_test_cached(spec, cache)
            self.assertEqual(r3["status"], "pass")
            self.assertFalse(r3["cache_hit"])

            # ASan uses a separate cache key and passes
            d_norm = ht.test_digest(spec, asan=False)
            d_asan = ht.test_digest(spec, asan=True)
            self.assertNotEqual(d_norm, d_asan)
            r_asan = ht.run_host_test_cached(spec, cache, asan=True)
            self.assertEqual(r_asan["status"], "pass", r_asan)
            self.assertFalse(r_asan["cache_hit"])
            r_asan_warm = ht.run_host_test_cached(spec, cache, asan=True)
            self.assertTrue(r_asan_warm["cache_hit"])

            # Live category test defaults to built_only without executing
            live_spec = ht.HostTestSpec(
                id="Synthetic/live_probe",
                name="live_probe",
                suite="Synthetic",
                repo_root=work,
                source="sample_test.cpp",
                include_dirs=(".",),
                compiler="c++",
                flags=("-std=c++17",),
                category="live",
            )
            r_live = ht.run_host_test_cached(live_spec, cache, include_live=False)
            self.assertEqual(r_live["status"], "built_only")
            self.assertEqual(r_live["rc"], 0)

    def test_cmd_test_list_json(self):
        buf = io.StringIO()
        args = argparse.Namespace(list=True, json=True, all=False, changed=False, asan=False,
                                  include_live=False, build_only=False, filter=None)
        with contextlib.redirect_stdout(buf):
            rc = ht.cmd_test(args)
        self.assertEqual(rc, 0)
        payload = json.loads(buf.getvalue())
        self.assertGreaterEqual(payload["total"], 70)
        self.assertEqual(len(payload["tests"]), payload["total"])


if __name__ == "__main__":
    unittest.main()
