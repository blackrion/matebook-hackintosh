# SPDX-License-Identifier: MIT
"""Regression checks against the actual database, after gen_native_cdb.py."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

from gen_native_cdb import DB, ROOT, MODULES, sources


sys.path.insert(0, str(ROOT/"matebook14-native/tools"))
from hacktion_lib import native


class NativeProfile(unittest.TestCase):
    def test_rates(self):
        from bench_toolchain import cache_rates
        stats = "direct_cache_hit 6\npreprocessed_cache_hit 2\ncache_miss 2\nlocal_storage_hit 99"
        rates = cache_rates(stats)
        self.assertEqual((rates["hit_pct"], rates["direct_pct"], rates["direct_share_of_hits_pct"]),
                         (80, 60, 75))
        self.assertIsNone(cache_rates("direct_cache_hit 0\npreprocessed_cache_hit 0\ncache_miss 0")["hit_pct"])

    def test_worktree_limit(self):
        from bench_toolchain import worktrees
        record = b"worktree /tmp/a b\0HEAD abc\0detached\0\0"
        self.assertFalse(worktrees(record*15)["warning"])
        self.assertTrue(worktrees(record*16)["warning"])

    def test_summary(self):
        from bench_toolchain import summary, last_analysis
        from contextlib import redirect_stdout
        from io import StringIO
        entries = [dict(file=m+"/unit.c") for m in MODULES]
        gate = dict(status="passed", checks=dict(analyzer=dict(status="skipped")))
        args = (dict(count=4, warning=""), dict(hit_pct=0), {"ms": 11, "exit": 0, "violations": 0},
                {"ms": 1200, "exit": 0}, gate)
        out = StringIO()
        with redirect_stdout(out):
            self.assertEqual(summary(entries, *args), 0)
            self.assertEqual(summary(entries[:-1], *args), 1)
            gate["status"] = "failed"
            self.assertEqual(summary(entries, *args), 1)
        for text in ["--gate passed", "--gate failed", "Clang SA gate skipped", "0.00%", "violations=0",
                     *(m+"=1" for m in MODULES)]:
            self.assertIn(text, out.getvalue())
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"report"
            report = dict(checkout="other", utc="yesterday", checks=dict(analyzer=dict(
                status="passed", metrics=dict(warnings=0))))
            path.write_text(json.dumps(report))
            self.assertEqual(last_analysis(path), "unknown")
            report["checkout"] = str(ROOT)
            path.write_text(json.dumps(report))
            self.assertIn("passed @ yesterday warnings=0", last_analysis(path))

    def test_profile_entry(self):
        from unittest.mock import patch
        import runpy
        parser = runpy.run_path(str(ROOT/"hacktion"))["build_parser"]()
        with patch.object(native, "run") as run:
            args = parser.parse_args(["native", "--profile"])
            args.func(args)
            run.assert_called_once_with(*native.PY, "scripts/bench_toolchain.py")
            for flag in ("--fast", "--changed", "--codeql", "--all-tests"):
                with self.assertRaises(SystemExit):
                    native.run_native(parser.parse_args(["native", "--profile", flag]))


class NativeChanges(unittest.TestCase):
    def test_all_tests_entry(self):
        from unittest.mock import patch
        import runpy
        parser = runpy.run_path(str(ROOT/"hacktion"))["build_parser"]()
        with patch.object(native, "run") as run:
            args = parser.parse_args(["native", "--all-tests"])
            args.func(args)
            run.assert_called_once_with(*native.PY, "scripts/run_repo_tests_fast.py")
            for flag in ("--fast", "--changed", "--codeql"):
                with self.assertRaises(SystemExit):
                    native.run_native(parser.parse_args(["native", "--all-tests", flag]))

    def test_module_paths(self):
        for module in MODULES:
            self.assertEqual(native.affected_modules([module+"/a b.c"]), {module})
        self.assertFalse(native.affected_modules(["README.md", "native-media-old/foo"]))
        self.assertFalse(native.affected_modules([]))

    def test_shared_paths(self):
        for path in ("scripts/gen_native_cdb.py", "hacktion", "matebook14-native/tools/hacktion_lib/native.py"):
            self.assertEqual(native.affected_modules([path]), set(MODULES))
        self.assertEqual(native.affected_modules(["native-metal/air/air_bc.h"]), {"native-metal", "native-kext"})
        self.assertEqual(native.affected_modules(["native-platform/scripts/native_build.sh"]), set(MODULES))
        self.assertEqual(native.affected_modules(["intelxe-mtl/kernel/IntelXe/uapi/xe.h"]),
                         {"native-metal", "native-media", "native-kext"})

    def test_git_changes(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as tmp, patch.object(native, "ROOT", Path(tmp)):
            def git(*args):
                subprocess.run(["git", *args], check=True, cwd=tmp, capture_output=True)
            git("init")
            for module in MODULES:
                (Path(tmp)/module).mkdir()
            old = Path(tmp)/"native-platform/sample"
            old.write_text("first")
            git("add", ".")
            git("-c", "user.email=test@example.invalid", "-c", "user.name=test", "commit", "-m", "base")
            self.assertFalse(native.changed_modules())
            old.write_text("modified")
            self.assertEqual(native.changed_modules(), {"native-platform"})
            git("mv", "native-platform/sample", "native-media/new name")
            (Path(tmp)/"native-input/untracked\nfile").touch()
            self.assertEqual(native.changed_modules(), {"native-input", "native-platform", "native-media"})


class NativeGate(unittest.TestCase):
    def setUp(self):
        import runpy
        self.parser = runpy.run_path(str(ROOT/"hacktion"))["build_parser"]()

    def invoke(self, paths, failure=None):
        from contextlib import redirect_stdout, redirect_stderr
        from io import StringIO
        from unittest.mock import patch
        args = self.parser.parse_args(["native", "--gate", "--json"])
        output = StringIO()
        calls = []

        def command(*args):
            calls.append(args[2:])
            if failure:
                raise failure

        def verify(args, modules, analyze):
            self.assertFalse(analyze)
            calls.append(modules)

        with patch.object(native, "changed_paths", return_value=paths), \
             patch.object(native, "run", side_effect=command), \
             patch.object(native, "verify_modules", side_effect=verify), \
             redirect_stdout(output), redirect_stderr(StringIO()):
            code = args.func(args)
        result = json.loads(output.getvalue())
        self.assertEqual(code, int(result["status"] == "failed"))
        return calls, result

    def test_clean_and_python_only(self):
        for paths in ([], ["native-platform/test_platform.py"]):
            calls, report = self.invoke(paths)
            self.assertEqual(calls[:2], [("scripts/gen_native_cdb.py", "--check"),
                                         ("scripts/run_native_ast_lint.py", "--strict")])
            self.assertEqual(len(calls), 2+bool(paths))
            self.assertEqual(report["checks"]["analyzer"]["status"], "skipped")

    def test_analyzer_scope_and_order(self):
        calls, report = self.invoke(["native-platform/test_platform.py", "native-media/vdbox/vecs.h",
                                     "native-kext/XeMTLDriver/XeMTLDevice.m"])
        self.assertEqual(calls[2], {"native-platform", "native-media", "native-kext"})
        self.assertEqual(calls[3], ("scripts/run_native_analyzer.py", "--strict",
                                    "--module", "native-kext", "--module", "native-media"))
        self.assertEqual(report["status"], "passed")

    def test_metal_c_is_not_silently_skipped(self):
        calls, report = self.invoke(["native-metal/air/air_bc.c"])
        self.assertEqual(calls[-1], ("scripts/run_native_analyzer.py", "--strict", "--module", "native-metal"))
        self.assertEqual(report["analyzed"], ["native-metal"])

    def test_fail_fast_and_conflicts(self):
        calls, result = self.invoke([], subprocess.CalledProcessError(1, "cdb"))
        self.assertEqual(len(calls), 1)
        self.assertEqual(result["checks"]["cdb"]["status"], "failed")
        for flag in ("--changed", "--fast", "--codeql", "--profile", "--all-tests"):
            with self.assertRaises(SystemExit):
                native.run_native(self.parser.parse_args(["native", "--gate", flag]))
        with self.assertRaises(SystemExit):
            native.run_native(self.parser.parse_args(["native", "--json"]))


class NativeCommands(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.entries = [e for e in json.loads(DB.read_text()) if Path(e["file"]).parts[0] in MODULES]
        cls.commands = {e["file"]: e["arguments"] for e in cls.entries}

    def test_coverage(self):
        self.assertEqual(set(self.commands), set(map(str, sources())))
        self.assertEqual(len(self.commands), len(self.entries))
        for e in self.entries:
            self.assertEqual(e["directory"], str(ROOT))
            self.assertEqual(e["arguments"][-2:], ["-c", e["file"]])

    def test_iokit_profiles(self):
        for name, define in (
            ("native-input/kext/FLMHTouchpad.cpp", "-DFLMH_INPUT_ALLOW_START=1"),
            ("native-input/keyboard/Hid.cpp", "-DFLMH_KBD_ALLOW_START=1"),
            ("native-platform/flmh-trim/FLMHPlatformNative.cpp", "-DFLMH_NATIVE_ALLOW_START=1"),
            ("native-kext/XeGraphics/XeGraphics.cpp", "-DKERNEL"),
            ("native-kext/XeFramebuffer/core/Display.cpp", "-DKERNEL"),
        ):
            args = self.commands[name]
            self.assertTrue({define, "-mkernel", "-fapple-kext", "-fno-rtti", "-fno-exceptions",
                             "-nostdinc", "-DKERNEL", "-std=c++17"} <= set(args), name)
            includes = [args[i+1] for i, a in enumerate(args) if a == "-isystem"]
            self.assertTrue(includes[0].endswith("Kernel.framework/Headers"))
            self.assertTrue((Path(includes[1])/"stddef.h").is_file())

    def test_transport_fixture(self):
        # This fixture includes XeTransport.c directly and needs its full header search path.
        flags = self.commands["native-kext/tests/encode_batches.c"][:-2]
        self.assertIn("-Inative-metal", flags)
        self.assertEqual(flags, self.commands["native-kext/XeMTLDriver/XeTransport.c"][:-2])

    def test_metal_air_fixtures(self):
        from unittest.mock import patch
        import gen_native_cdb as cdb
        with tempfile.TemporaryDirectory() as tmp, patch.object(cdb, "CACHE", Path(tmp)):
            header = Path(tmp)/"m1_air.inc"
            for name in ("pipeline_relocation.c", "metal_replay.m", "xe_metal_live_probe.m"):
                p = Path("native-kext/tests")/name
                args = self.commands[str(p)]
                self.assertIn("-I" + tmp, cdb.flags(p, Path("/sdk"), None, None, []))
                self.assertIn("m1_air.inc", cdb.missing_dependency(p, args))
                header.touch()
                if p.suffix == ".c":
                    self.assertIn("-Inative-metal", args)
                    self.assertIn("Mesa", cdb.missing_dependency(p, []))
                    self.assertIsNone(cdb.missing_dependency(p, ["/mesa/src/intel/genxml"]))
                else:
                    self.assertIsNone(cdb.missing_dependency(p, args))
                header.unlink()
            self.assertIsNone(cdb.missing_dependency(Path("native-kext/tests/metal_resources.m"), []))

    def test_offline_probes(self):
        for name in ("native-media/vdbox/encode_session.c", "native-media/vdbox/test_encode_session.c",
                     "native-platform/scheduler/qos_placement.c"):
            self.assertIn("-std=c11", self.commands[name])
        self.assertIn("-pthread", self.commands["native-platform/scheduler/qos_placement.c"])

    def test_user_profiles(self):
        for name, args in self.commands.items():
            p = Path(name)
            if p.suffix in (".m", ".mm"):
                self.assertIn("-fobjc-arc", args)
            if (p.suffix in (".m", ".mm", ".c") or p.parent.name == "tests" or
                    p.parts[0] in ("native-metal", "native-media") or p.name == "sim.cpp"):
                self.assertFalse({"-DKERNEL", "-mkernel", "-fapple-kext", "-nostdinc"} & set(args), name)
                self.assertIn("-isysroot", args)


class NativeAstLint(unittest.TestCase):
    def lint(self, fixtures, expected=0, strict=True, missing=False):
        if not missing and not (shutil.which(str(Path.home()/".local/bin/ast-grep")) or shutil.which("ast-grep")):
            self.skipTest("ast-grep unavailable")
        with tempfile.TemporaryDirectory() as tmp:
            for name, source in fixtures.items():
                (Path(tmp)/name).write_text(source)
            cmd = [sys.executable, "-B", str(ROOT/"scripts/run_native_ast_lint.py"), "--json", tmp]
            if strict:
                cmd.append("--strict")
            env = dict(os.environ, HOME=tmp, PATH=tmp) if missing else None
            result = subprocess.run(cmd, capture_output=True, text=True, env=env)
            self.assertEqual(result.returncode, expected, result.stderr + result.stdout)
            return json.loads(result.stdout)

    def test_forbidden_nodes(self):
        report = self.lint({
            "legacy.c": 'void f(){anv_foo(); avcodec_open2(); avformat_close_input();}',
            "driver.cpp": 'void g(){__asm__ volatile("wrmsr" : : "c"(x)); IOLog(buf); kprintf(msg); asm("nop\\n\\twrmsr");}',
            "types.hpp": 'NMXAccel *a; void h(){NVRM::foo();(OSObject *)ptr;}',
            "api.h": 'void i(){vkCreateDevice(); vkCmdDraw();}',
        }, expected=1)
        self.assertEqual(report["files"], 4)
        self.assertCountEqual([f["rule"] for f in report["findings"]],
                              ["legacy-stack"]*7 + ["kernel-wrmsr"]*2 + ["kernel-osobject-cast"]
                              + ["kernel-log-format"]*2)

    def test_comments_literals_and_objc(self):
        report = self.lint({
            "safe.cpp": '''// anv_foo(); asm("wrmsr");
                /* NMXAccel NVRM vkCmdDraw() */
                void f(){ IOLog("avcodec_open2() %s", buf); kprintf("wrmsr"); }''',
            "message.mm": 'void g(){[self bar]; anv_foo();}',
            "message.m": 'void h(){[self bar]; avcodec_open2();}',
        })
        self.assertEqual((report["files"], report["violations"]), (1, 0))

    def test_missing_tool(self):
        for strict, status in ((False, "SKIP"), (True, "ERROR")):
            report = self.lint({}, expected=int(strict), strict=strict, missing=True)
            self.assertEqual(report["status"], status)
            self.assertIn("ast-grep", report["reason"])


class ParallelDiscovery(unittest.TestCase):
    def test_isolation_counts_and_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            def run():
                return subprocess.run([sys.executable, "-B", str(ROOT/"scripts/run_repo_tests_fast.py"),
                                       "-s", tmp, "-j", "2"], capture_output=True, text=True)
            root = Path(tmp)
            self.assertNotEqual(run().returncode, 0)
            for name in ("a", "b"):
                (root/f"test_{name}.py").write_text("""import unittest
class Example(unittest.TestCase):
    def test_ok(self): pass
    def test_skip(self): self.skipTest('skip')
""")
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("discovered=4 total=4 passed=2 skipped=2", result.stdout)
            with (root/"test_a.py").open("a") as f:
                f.write("    def test_fail(self): self.fail('diagnostic')\n")
            result = run()
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("failed=1", result.stdout)
            self.assertIn("diagnostic", result.stderr)
            (root/"test_a.py").write_text("raise ImportError('broken')")
            self.assertNotEqual(run().returncode, 0)
            self.assertFalse((root/"__pycache__").exists())


if __name__ == "__main__":
    unittest.main()
