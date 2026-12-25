"""Regression tests for root fastbuild argument parsing, locking, defaults, and shims."""
from __future__ import annotations

import contextlib
import io
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

NATIVE = Path(__file__).resolve().parents[1]
ROOT = NATIVE.parent
FASTBUILD_PATH = ROOT / "fastbuild"
fast = runpy.run_path(str(FASTBUILD_PATH))


def _make_fake_root(tmp: Path) -> tuple[Path, Path, Path]:
    root = tmp.resolve()
    build_py = root / "intelxe-mtl/kernel/IntelXe/build.py"
    build_py.parent.mkdir(parents=True, exist_ok=True)
    build_py.write_text("#!/usr/bin/env python3\n", encoding="utf-8")
    build_sh = root / "intelxe-mtl/nullmoth/build/build-intelxe.sh"
    build_sh.parent.mkdir(parents=True, exist_ok=True)
    build_sh.write_text("#!/bin/bash\n", encoding="utf-8")
    return root, build_py, build_sh


class FastbuildTests(unittest.TestCase):
    def test_default_outputs_target_devtools_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, build_py, build_sh = _make_fake_root(Path(tmp))
            expected_default = (root / ".devtools/build").resolve()
            clean_env = {k: v for k, v in os.environ.items() if k not in ("FASTBUILD_OUT", "OUT")}

            with patch.dict(os.environ, clean_env, clear=True):
                cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"]([], root)
                self.assertEqual(out, expected_default)
                self.assertEqual(cmd[-2:], ["--output", str(expected_default)])
                self.assertFalse(uses_out)
                self.assertFalse(explicit)
                self.assertTrue(is_py)

                cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](
                    [sys.executable, str(build_py), "--only", "IntelXe"], root
                )
                self.assertEqual(out, expected_default)
                self.assertEqual(cmd[-2:], ["--output", str(expected_default)])
                self.assertFalse(uses_out)
                self.assertFalse(explicit)
                self.assertTrue(is_py)
                self.assertNotIn("intelxe-mtl/build", str(out))

                cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](
                    ["bash", str(build_sh), "kexts"], root
                )
                self.assertEqual(out, expected_default)
                self.assertEqual(cmd, ["bash", str(build_sh), "kexts"])
                self.assertTrue(uses_out)
                self.assertFalse(explicit)
                self.assertFalse(is_py)

    def test_output_flag_variants_for_build_py(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, build_py, _ = _make_fake_root(Path(tmp))
            custom = (root / "custom-out").resolve()
            clean_env = {k: v for k, v in os.environ.items() if k not in ("FASTBUILD_OUT", "OUT")}

            cases = [
                # Leading --output=PATH before executable (previously dropped!)
                [f"--output={custom}", sys.executable, str(build_py), "--only", "IntelXe"],
                # Leading --output PATH before executable (previously corrupted cmd[0]!)
                ["--output", str(custom), sys.executable, str(build_py), "--only", "IntelXe"],
                # Trailing --output=PATH after executable
                [sys.executable, str(build_py), "--only", "IntelXe", f"--output={custom}"],
                # Trailing --output PATH after executable
                [sys.executable, str(build_py), "--only", "IntelXe", "--output", str(custom)],
            ]
            with patch.dict(os.environ, clean_env, clear=True):
                for argv in cases:
                    with self.subTest(argv=argv):
                        cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](argv, root)
                        self.assertEqual(cmd[0], sys.executable)
                        self.assertEqual(out, custom)
                        self.assertEqual(cmd[-2:], ["--output", str(custom)])
                        self.assertFalse(uses_out)
                        self.assertTrue(explicit)
                        self.assertTrue(is_py)

                # Standalone leading --output=PATH with no command defaults to IntelXeFB
                cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](
                    [f"--output={custom}"], root
                )
                self.assertEqual(cmd[0], sys.executable)
                self.assertIn("--only", cmd)
                self.assertEqual(out, custom)
                self.assertEqual(cmd[-2:], ["--output", str(custom)])
                self.assertTrue(explicit)
                self.assertTrue(is_py)

    def test_output_flag_variants_for_build_sh_and_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, build_py, build_sh = _make_fake_root(Path(tmp))
            custom = (root / "sh-out").resolve()
            env_out = (root / "env-out").resolve()

            with patch.dict(os.environ, {"OUT": str(env_out)}, clear=False):
                cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](
                    ["bash", str(build_sh), "plugin-only"], root
                )
                self.assertEqual(out, env_out)
                self.assertTrue(uses_out)
                self.assertTrue(explicit)
                self.assertFalse(is_py)

            # Explicit --output overrides OUT and is stripped from build-intelxe.sh argv
            for flag_args in (["--output", str(custom)], [f"--output={custom}"]):
                with self.subTest(flag_args=flag_args):
                    cmd, out, uses_out, explicit, is_py = fast["_resolve_command_and_output"](
                        [*flag_args, "bash", str(build_sh), "plugin-only"], root
                    )
                    self.assertEqual(cmd, ["bash", str(build_sh), "plugin-only"])
                    self.assertEqual(out, custom)
                    self.assertTrue(uses_out)
                    self.assertTrue(explicit)
                    self.assertFalse(is_py)

            # Reject ambiguous/invalid forms
            bad_invocations = [
                ["--output"],
                ["--output="],
                ["--out", str(custom), sys.executable, str(build_py)],
                ["--output", str(custom), f"--output={env_out}", sys.executable, str(build_py)],
            ]
            for bad in bad_invocations:
                with self.subTest(bad=bad), contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as ctx:
                        fast["_resolve_command_and_output"](bad, root)
                    self.assertEqual(ctx.exception.code, 2)

    def test_fastbuild_auto_out_and_env_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, build_py, _ = _make_fake_root(Path(tmp))
            captured: list[tuple[str, list[str], dict[str, str]]] = []

            def fake_execvpe(prog, argv, env):
                captured.append((prog, list(argv), dict(env)))
                raise StopIteration

            fast_mod = runpy.run_path(str(FASTBUILD_PATH))
            clean_env = {
                k: v
                for k, v in os.environ.items()
                if k not in ("FASTBUILD_OUT", "OUT", "FASTBUILD_AUTO_OUT", "LLVM_CACHE_CAS_PATH", "FASTBUILD_SHIM_CACHE_DIR")
            }

            # Point __file__ inside fast_mod['main'] globals to our isolated fake root
            with patch.dict(fast_mod["main"].__globals__, {"__file__": str(root / "fastbuild")}), \
                 patch.object(os, "execvpe", side_effect=fake_execvpe):
                # 1) FASTBUILD_AUTO_OUT=1 allocates isolated output under .devtools/build-auto/
                with patch.dict(os.environ, {**clean_env, "FASTBUILD_AUTO_OUT": "1"}, clear=True):
                    with self.assertRaises(StopIteration):
                        fast_mod["main"]([sys.executable, str(build_py), "--only", "IntelXe"])
                _, argv1, env1 = captured[-1]
                auto_out = Path(env1["FASTBUILD_OUT"])
                self.assertTrue(str(auto_out).startswith(str((root / ".devtools/build-auto").resolve())))
                self.assertEqual(argv1[-2:], ["--output", str(auto_out)])

                # 2) Explicit --output=PATH takes precedence over FASTBUILD_AUTO_OUT=1
                explicit_dir = (root / "explicit-build").resolve()
                with patch.dict(os.environ, {**clean_env, "FASTBUILD_AUTO_OUT": "1"}, clear=True):
                    with self.assertRaises(StopIteration):
                        fast_mod["main"]([f"--output={explicit_dir}", sys.executable, str(build_py), "--only", "IntelXe"])
                _, argv2, env2 = captured[-1]
                self.assertEqual(Path(env2["FASTBUILD_OUT"]), explicit_dir)
                self.assertEqual(argv2[-2:], ["--output", str(explicit_dir)])

                # 3) FASTBUILD_OUT env sets output for build.py when no CLI --output is passed
                env_dir = (root / "env-fast-out").resolve()
                with patch.dict(os.environ, {**clean_env, "FASTBUILD_OUT": str(env_dir)}, clear=True):
                    with self.assertRaises(StopIteration):
                        fast_mod["main"]([sys.executable, str(build_py), "--only", "IntelXeFB"])
                _, argv3, env3 = captured[-1]
                self.assertEqual(Path(env3["FASTBUILD_OUT"]), env_dir)
                self.assertEqual(argv3[-2:], ["--output", str(env_dir)])

    def test_generated_shims_have_valid_bash_syntax(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            bin_dir = fast["_ensure_compiler_shims"](root)
            for name in ("xcrun", "clang", "clang++", "c++"):
                shim = bin_dir / name
                self.assertTrue(shim.is_file())
                self.assertTrue(os.access(shim, os.X_OK))
                cp = subprocess.run(["bash", "-n", str(shim)], capture_output=True, text=True)
                self.assertEqual(cp.returncode, 0, f"{name} syntax error: {cp.stderr}")


if __name__ == "__main__":
    unittest.main()
