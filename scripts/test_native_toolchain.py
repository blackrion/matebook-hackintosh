# SPDX-License-Identifier: MIT
"""Regression checks against the actual database, after gen_native_cdb.py."""
from pathlib import Path
import json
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


if __name__ == "__main__":
    unittest.main()
