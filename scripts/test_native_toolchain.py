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

    def test_shared_object_and_distinct_kernel_build(self):
        from types import SimpleNamespace
        from unittest.mock import patch
        args = SimpleNamespace(fast=False, codeql=False, changed=False)
        files = [f"native-input/tests/{name}.cpp" for name in ("keyboard", "sim", "mt2")]
        entries = [dict(file=p, arguments=["clang++", "-c", p]) for p in files]
        source = "native-input/keyboard/Set1.cpp"
        entries.append(dict(file=source, arguments=["clang++", "-mkernel", "-c", source]))
        with patch.object(native, "generate", return_value=entries), patch.object(native, "run") as run, \
             patch.object(native, "check_sources"), patch.object(native, "KDK", ROOT/"no-kdk"):
            native.verify_modules(args, {"native-input"}, analyze=False)
        commands = [call.args for call in run.call_args_list if "-c" in call.args]
        self.assertEqual(len(commands), len(files)+2)
        for path in files:
            self.assertEqual(sum(path in cmd for cmd in commands), 1)
        variants = [cmd for cmd in commands if source in cmd]
        self.assertCountEqual(["-mkernel" in cmd for cmd in variants], [True, False])
        self.assertNotEqual(variants[0][-1], variants[1][-1])

    def test_module_paths(self):
        for module in MODULES:
            self.assertEqual(native.affected_modules([module+"/a b.c"]), {module})
        self.assertFalse(native.affected_modules(["README.md", "native-media-old/foo"]))
        self.assertFalse(native.affected_modules([]))

    def test_shared_paths(self):
        for path in ("scripts/gen_native_cdb.py", "hacktion", "matebook14-native/tools/hacktion_lib/native.py",
                     "matebook14-native/tools/references.py"):
            self.assertEqual(native.affected_modules([path]), set(MODULES))
        self.assertEqual(native.affected_modules(["native-metal/air/air_bc.h"]), {"native-metal", "native-kext"})
        self.assertEqual(native.affected_modules(["native-platform/scripts/native_build.sh"]), set(MODULES))
        self.assertFalse(native.affected_modules(["intelxe-mtl/kernel/IntelXe/uapi/xe_drm.h"]))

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
            self.assertEqual(calls[:3], [("scripts/gen_native_cdb.py", "--check"),
                                         ("scripts/run_native_ast_lint.py", "--strict"),
                                         ("scripts/check_anti_drift.py",)])
            self.assertEqual(len(calls), 3+bool(paths))
            self.assertEqual(report["checks"]["analyzer"]["status"], "skipped")

    def test_analyzer_scope_and_order(self):
        calls, report = self.invoke(["native-platform/test_platform.py", "native-media/vdbox/vecs.h",
                                     "native-kext/XeMTLDriver/XeMTLDevice.m"])
        self.assertEqual(calls[3], {"native-platform", "native-media", "native-kext"})
        self.assertEqual(calls[4], ("scripts/run_native_analyzer.py", "--strict",
                                    "--module", "native-kext", "--module", "native-media"))
        self.assertEqual(report["status"], "passed")

    def test_metal_c_is_not_silently_skipped(self):
        calls, report = self.invoke(["native-metal/tests/generic_v4.c"])
        self.assertEqual(calls[-1], ("scripts/run_native_analyzer.py", "--strict", "--module", "native-metal"))
        self.assertEqual(report["analyzed"], ["native-metal"])
        for path in ("air/air_bc.c", "compiler/air_render.c", "xe_submit/generic_encoder.c"):
            _, report = self.invoke(["native-metal/"+path])
            self.assertEqual(report["analyzed"], ["native-kext", "native-metal"])
        self.assertEqual(native.affected_modules(["native-metal/scripts/mesa_brw.py"]),
                         {"native-metal", "native-media", "native-kext"})

    def test_fail_fast_and_conflicts(self):
        calls, result = self.invoke([], subprocess.CalledProcessError(1, "cdb"))
        self.assertEqual(len(calls), 1)
        self.assertEqual(result["checks"]["cdb"]["status"], "failed")
        for flag in ("--changed", "--fast", "--codeql", "--profile", "--all-tests"):
            with self.assertRaises(SystemExit):
                native.run_native(self.parser.parse_args(["native", "--gate", flag]))
        with self.assertRaises(SystemExit):
            native.run_native(self.parser.parse_args(["native", "--json"]))


class SourceDiscovery(unittest.TestCase):
    def test_script_errors_propagate_without_execution(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as tmp, patch.object(native, "run"):
            script = Path(tmp)/"script with spaces.sh"
            marker = Path(tmp)/"executed"
            script.write_text(f'touch "{marker}"\n')
            native.check_sources([tmp])
            self.assertFalse(marker.exists())
            script.write_text("if true; then\n")
            with self.assertRaises(subprocess.CalledProcessError):
                native.check_sources([tmp])
            script.unlink()
            (Path(tmp)/"broken.py").write_text("def broken(\n")
            with self.assertRaises(SyntaxError):
                native.check_sources([tmp])

    def test_prune_before_descent(self):
        from unittest.mock import patch
        import gen_native_cdb as cdb
        from run_native_ast_lint import targets
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            module = root/"native-kext"
            for folder in ("src", "build/mesa", "src/build-debug", "src/.hidden"):
                (module/folder).mkdir(parents=True)
                (module/folder/"unit.cpp").touch()
            (module/"src/link").symlink_to(module, target_is_directory=True)
            (module/"src/api.h").touch()
            (module/"src/test.sh").touch()
            unit = module/"src/unit.cpp"
            with patch.object(cdb, "ROOT", root), patch.object(cdb, "MODULES", (module.name,)), \
                 patch("os.scandir", wraps=os.scandir) as scan:
                self.assertEqual(list(cdb.sources()), [unit.relative_to(root)])
                self.assertEqual(targets([module, unit]), [module/"src/api.h", unit])
                self.assertEqual(list(cdb.source_files(module, (".py", ".sh"))), [module/"src/test.sh"])
                visited = {Path(call.args[0]) for call in scan.call_args_list}
                self.assertEqual(visited, {module, module/"src"})


class NativeInputs(unittest.TestCase):
    def test_brw_mode_and_abi(self):
        from unittest.mock import patch
        import mesa_brw as brw
        with tempfile.TemporaryDirectory() as tmp, patch.object(brw, "roots", return_value=(Path(tmp),)), \
             patch.object(brw, "TARGETS", ["lib.a"]), patch.object(brw, "run", side_effect=AssertionError("rebuilt")):
            build = Path(tmp)/"build-validate"
            (Path(tmp)/"src/include").mkdir(parents=True)
            (build/brw.PACK).parent.mkdir(parents=True)
            (build/brw.PACK).touch()
            (build/"lib.a").write_bytes(b"test")
            info = build/"meson-info/intro-buildoptions.json"
            info.parent.mkdir()
            opts = {"llvm":"disabled", "spirv-tools":"disabled", "vulkan-drivers":[],
                    "gallium-drivers":[], "buildtype":"debugoptimized"}
            info.write_text(json.dumps([dict(name=k, value=v) for k, v in opts.items()]))
            db = build/"compile_commands.json"
            db.write_text(json.dumps([dict(file="src/nir_builder.c", command="clang -DTEST=1")]))
            self.assertEqual(brw.prepare(True, 1), build)
            self.assertIsNone(brw.locate(False))
            self.assertIn("-DTEST=1", brw.mesa()[1])
            db.write_text(json.dumps([dict(file="src/nir_builder.c", command="clang -DNDEBUG=1")]))
            with self.assertRaisesRegex(SystemExit, "assertions"):
                brw.flags(build)
            opts["vulkan-drivers"] = ["intel"]
            info.write_text(json.dumps([dict(name=k, value=v) for k, v in opts.items()]))
            with self.assertRaisesRegex(SystemExit, "vulkan-drivers"):
                brw.flags(build)

    def test_guc_requires_verified_input(self):
        import hashlib
        from unittest.mock import patch
        import gen_native_cdb as cdb
        with tempfile.TemporaryDirectory() as tmp, patch.object(cdb, "ROOT", Path(tmp)), \
             patch.object(cdb, "CACHE", Path(tmp)/"cache"), patch.dict(os.environ):
            os.environ.pop("XE_GUC_CSS", None)
            css = Path(tmp)/"intelxe-mtl/firmware/mtl_guc_70.bin"
            css.parent.mkdir(parents=True)
            old = Path(tmp)/"native-kext/build/mtl_css.inc"
            old.parent.mkdir(parents=True)
            old.touch()
            provider = Path("native-kext/XeGraphics/hw/Provider.cpp")
            def flags():
                return cdb.flags(provider, Path(tmp), Path(tmp), None, [], guc=cdb.guc_header(Path(tmp), False))
            self.assertIn("-DXE_ALLOW_LIVE_HW_START=0", flags())
            os.environ["XE_GUC_CSS"] = str(css)
            with self.assertRaisesRegex(SystemExit, "missing XE_GUC_CSS"):
                flags()
            data = bytes(320320)
            css.with_name("probe-guc.sha256").write_text(hashlib.sha256(data).hexdigest()+"  i915/mtl_guc_70.bin\n")
            css.write_bytes(data)
            self.assertIn("-I"+str(cdb.CACHE), flags())
            header = cdb.guc_header(Path(tmp), True)
            header.write_bytes(b"stale")
            with self.assertRaisesRegex(SystemExit, "stale GuC header"):
                cdb.guc_header(Path(tmp), True)
            self.assertIn("-DXE_ALLOW_LIVE_HW_START=1", flags())
            css.write_bytes(b"!"+data[1:])
            with self.assertRaisesRegex(SystemExit, "invalid GuC CSS"):
                flags()
            del os.environ["XE_GUC_CSS"]
            css.unlink()
            self.assertIn("-DXE_ALLOW_LIVE_HW_START=0", flags())

    def test_workspace_writer_includes_both_owners(self):
        from unittest.mock import patch
        import gen_native_cdb as cdb
        import references
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for folder in (*MODULES, "matebook14-native", "intelxe-mtl", "scripts"):
                (root/folder).symlink_to(ROOT/folder, target_is_directory=True)
            subprocess.run(["git", "init", "-q", tmp], check=True)
            db = root/"compile_commands.json"
            with patch.object(cdb, "ROOT", root), patch.object(cdb, "CACHE", root/"cache"), \
                 patch.object(cdb, "DB", db), patch.object(references, "ROOT", root/"matebook14-native"), \
                 patch.object(sys, "argv", ["references.py", "compdb", "--write"]), patch.object(sys, "path", sys.path.copy()):
                self.assertEqual(references.main(), 0)
                entries = cdb.generate(check=True)
                names = [entry["file"] for entry in entries]
                self.assertEqual(len(names), len(set(names)))
                self.assertTrue(set(map(str, cdb.sources())) < set(names))
                self.assertTrue(any("matebook14-native/" in name for name in names))

    def test_smoke_does_not_own_clangd_database(self):
        from unittest.mock import patch
        from types import SimpleNamespace
        from gen_native_cdb import kernel
        expected = {e["file"]: e["arguments"] for e in json.loads(DB.read_text()) if "arguments" in e}
        with patch.object(native, "generate", side_effect=AssertionError("unexpected database access")), \
             patch.object(native, "check_sources"), patch.object(native, "run") as run:
            native.verify_modules(SimpleNamespace(fast=True, codeql=False, changed=False), set(MODULES))
        checked = set()
        for call in run.call_args_list:
            cmd = call.args
            if "-c" in cmd:
                file = cmd[cmd.index("-c")+1]
                if not kernel(Path(file)):
                    self.assertEqual(list(cmd[-2-len(expected[file]):-2]), expected[file])
                    checked.add(Path(file).parts[0])
        self.assertEqual(checked, set(MODULES))


class AntiDriftGate(unittest.TestCase):
    def test_catches_drift_fake_tests_and_hook_contracts(self):
        import check_anti_drift as drift
        self.assertEqual(drift.check_repo(ROOT), [])
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for mod in ("native-kext", "native-metal", "native-media"):
                (root / mod / "tests").mkdir(parents=True)
            (root / "native-kext/README.md").write_text("line\n" * 125)
            (root / "native-kext/Live.m").write_text(
                "+ (void)load { class_addProtocol(self, p); }\n"
                "int f(struct s *in) { if (in->reserved0[0] != 0) return 5; return 0; }\n"
            )
            (root / "native-metal/tests/orphan.metal").write_text("kernel void k() {}\n")
            (root / "native-media/tests/test_fake.c").write_text(
                "#include <VideoToolbox/VideoToolbox.h>\nint main(void) { return 0; }\n"
            )
            (root / "native-media/tests/test_stub.py").write_text(
                'for tool in ("file", "codesign", "otool", "nm"):\n    (p / tool).write_text("x")\n'
            )
            rules = {f["rule"] for f in drift.check_repo(root)}
            self.assertEqual(
                rules,
                {"readme-bloat", "legacy-or-runtime-patch", "phantom-reserved-defense",
                 "orphan-native-file", "fake-test"},
            )

        def invoke_hook(payload):
            res = subprocess.run(
                [sys.executable, "-B", str(ROOT / "scripts/check_anti_drift.py"), "--hook"],
                input=json.dumps(payload), text=True, capture_output=True, check=True,
            )
            return json.loads(res.stdout)

        self.assertEqual(invoke_hook({"hookEventName": "Stop", "cwd": str(ROOT), "fullyIdle": True}),
                         {"decision": "allow"})
        self.assertEqual(invoke_hook({"hook_event_name": "Stop", "cwd": str(ROOT), "stop_hook_active": False}),
                         {})
        self.assertEqual(invoke_hook({"hook_event_name": "Stop", "cwd": "/tmp", "stop_hook_active": False}),
                         {})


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

    def test_production_metal_without_legacy_uapi(self):
        from gen_native_cdb import missing_dependency
        file = "native-kext/XeMTLDriver/XeMTLDevice.m"
        self.assertNotIn("-Inative-kext/build", self.commands[file])
        self.assertIn("-Inative-metal", self.commands["native-kext/tests/encode_batches.c"])
        for unit, args in self.commands.items():
            self.assertFalse(any("intelxe-mtl/kernel/IntelXe/uapi" in flag for flag in args), unit)
        for unit in (file, "native-metal/xe_submit/generic_encoder.c", "native-kext/tests/encode_batches.c",
                     "native-metal/compiler/air_to_intel.c", "native-media/avd_driver/factory.c"):
            self.assertFalse(any("intelxe-mtl/" in flag for flag in self.commands[unit]), unit)
        self.assertIsNone(missing_dependency(Path(file), ["/mesa/src/intel/genxml"]))

    def test_metal_air_fixtures(self):
        from unittest.mock import patch
        import gen_native_cdb as cdb
        with tempfile.TemporaryDirectory() as tmp, patch.object(cdb, "CACHE", Path(tmp)):
            header = Path(tmp)/"m1_air.inc"
            for name in ("pipeline_relocation.c", "m1_compile.c", "metal_replay.m", "xe_metal_live_probe.m", "xe_m1_live_probe.c"):
                p = Path("native-kext") / ("tools" if name == "xe_m1_live_probe.c" else "tests") / name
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


class NativeAnalyzer(unittest.TestCase):
    def test_strict_covers_database(self):
        from contextlib import redirect_stdout
        from io import StringIO
        from unittest.mock import patch
        import run_native_analyzer as analyzer
        out = StringIO()
        def clean(entry):
            return dict(file=entry["file"], exit_code=0, warnings=[], diagnostics="")
        with patch.object(sys, "argv", ["analyzer", "--strict", "--json"]), \
             patch.object(analyzer, "analyze", side_effect=clean), redirect_stdout(out):
            self.assertEqual(analyzer.main(), 0)
        result = json.loads(out.getvalue())
        analyzed = [r["file"] for r in result["results"]]
        self.assertCountEqual(analyzed + list(result["skipped"]), map(str, sources()))
        self.assertEqual(set(result["modules"]), set(MODULES))

    def test_analyzer_only_header_invalidation(self):
        from unittest.mock import patch
        from run_native_analyzer import analyze
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, CCACHE_DIR=tmp+"/cache"):
            file, header = Path(tmp)/"value.c", Path(tmp)/"option.h"
            file.write_text('#ifdef __clang_analyzer__\n#include "option.h"\n#endif\n'
                            'int value(int i) { int x;\n#if FLAG\nx=i*2;\n#endif\nx=i; return x; }\n')
            entry = dict(file=str(file), arguments=["clang", "-std=c11", "-c", str(file)])
            header.write_text("#define FLAG 0\n")
            self.assertFalse(analyze(entry)["diagnostics"])
            self.assertFalse(analyze(entry)["diagnostics"])
            stamp = header.stat().st_mtime_ns
            header.write_text("#define FLAG 1\n")
            os.utime(header, ns=(stamp, stamp))
            warning = analyze(entry)
            self.assertTrue(warning["warnings"])
            self.assertIn("note:", warning["diagnostics"])
            with patch.dict(os.environ, HACKTION_NO_CCACHE="1"):
                self.assertEqual(warning, analyze(entry))
            header.unlink()
            self.assertNotEqual(analyze(entry)["exit_code"], 0)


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
            "legacy.c": 'void f(){anv_foo(); avcodec_open2(); avformat_close_input(); drm_xe_gem_create();}',
            "driver.cpp": 'void g(){__asm__ volatile("wrmsr" : : "c"(x)); IOLog(buf); kprintf(msg); asm("nop\\n\\twrmsr");}',
            "types.hpp": 'NMXAccel *a; void h(){NVRM::foo();(OSObject *)ptr;}',
            "api.h": 'void i(){vkCreateDevice(); vkCmdDraw();}',
        }, expected=1)
        self.assertEqual(report["files"], 4)
        self.assertCountEqual([f["rule"] for f in report["findings"]],
                              ["legacy-stack"]*8 + ["kernel-wrmsr"]*2 + ["kernel-osobject-cast"]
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
            self.assertIn("SKIP test_a.Example.test_skip: skip", result.stdout)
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
