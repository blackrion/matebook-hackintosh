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


if __name__ == "__main__":
    unittest.main()
