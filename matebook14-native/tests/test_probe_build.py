"""Offline build contracts. All generated binaries and fixtures are temporary."""
from concurrent.futures import ThreadPoolExecutor
import contextlib
import io
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

NATIVE = Path(__file__).resolve().parents[1]
ROOT = NATIVE.parent
TOOLS = NATIVE / "tools"
SUITE = TOOLS / "perf-suite"
sys.path.insert(0, str(SUITE))
import baseline
import native_mac_gate as gate
import probe_manifest as probes

hack = runpy.run_path(str(ROOT / "hacktion"))
fast = runpy.run_path(str(ROOT / "fastbuild"))


class ProbeBuild(unittest.TestCase):
    def test_cache_inputs(self):
        with tempfile.TemporaryDirectory(prefix="probe copy ") as tmp:
            work = Path(tmp)
            cache = work / "cache"
            header = work / "mini.h"
            header.write_text("#define MINI_VAL 1\n")
            c_src = work / "mini_probe.c"
            c_src.write_text('#include "mini.h"\nint main(void) { return MINI_VAL - 1; }\n')
            m_src = work / "mini_objc.m"
            m_src.write_text('#import "mini.h"\nint main(void) { return MINI_VAL - 1; }\n')

            def build(src):
                rc, exe = hack["_cached_native_probe"](src, cache)
                self.assertEqual(rc, 0)
                self.assertTrue(os.access(exe, os.X_OK))
                return exe

            # Concurrent compilation of the same source produces a single clean artifact
            with ThreadPoolExecutor(max_workers=4) as pool:
                results = list(pool.map(lambda _: hack["_cached_native_probe"](c_src, cache), range(4)))
            self.assertTrue(all(rc == 0 and exe.is_file() and os.access(exe, os.X_OK) for rc, exe in results))
            self.assertEqual(len({exe for _, exe in results}), 1)
            first = results[0][1]

            # Cache hit preserves binary without recompile
            stamp = first.stat().st_mtime_ns
            self.assertEqual(build(c_src), first)
            self.assertEqual(first.stat().st_mtime_ns, stamp)

            # Local header change invalidates digest for both real pixel probe copy and lightweight probe
            pixel_copy = work / probes.source_path("pixel").name
            shutil.copy(TOOLS / probes.source_path("pixel"), pixel_copy)
            common_h = work / "common.h"
            shutil.copy(SUITE / "common.h", common_h)
            pixel_before = hack["_probe_digest"](pixel_copy)
            common_h.write_text(common_h.read_text() + "\n// local header change\n")
            self.assertNotEqual(pixel_before, hack["_probe_digest"](pixel_copy))

            header.write_text("#define MINI_VAL 2\n")
            second = build(c_src)
            self.assertNotEqual(first, second)

            # Compiler FLAGS change invalidates digest & cache key
            digest_base = hack["_probe_digest"](c_src)
            with patch.object(probes, "FLAGS", (*probes.FLAGS, "-DTEST_INPUT=1")):
                self.assertNotEqual(digest_base, hack["_probe_digest"](c_src))

            # Minimal ObjC probe verifies compilation + FRAMEWORKS invalidation without heavy 10-framework builds
            with patch.object(probes, "FRAMEWORKS", ("Foundation",)):
                objc_first = build(m_src)
                objc_digest_1 = hack["_probe_digest"](m_src)
            with patch.object(probes, "FRAMEWORKS", ("Foundation", "IOKit")):
                self.assertNotEqual(objc_digest_1, hack["_probe_digest"](m_src))
            self.assertTrue(os.access(objc_first, os.X_OK))

    def test_output_boundaries(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stderr(io.StringIO()):
            root = Path(tmp).resolve()
            alias = root / "alias"
            alias.symlink_to(root / "qos-study")
            guard = hack["_guard_output_path"]
            writable = fast["_guard_writable_dir"]
            with patch.dict(guard.__globals__, ROOT=root, NATIVE_REPO=root / "matebook14-native"):
                for path in [Path("/"), root, Path("/dev/null"), Path("/Library/test"), alias / "out",
                             *(root / name / "out" for name in ("EFI-backup-private", "qos-study",
                               "Snapdragon-Hackintosh", "hackintosh-matebook14-tahoe", "mtl-scheduler-lab"))]:
                    with self.subTest(path=path):
                        with self.assertRaises(ValueError):
                            guard(path, "output")
                        with self.assertRaises(SystemExit) as error:
                            writable(path, root, "output")
                        self.assertEqual(error.exception.code, 2)
                active = root / "matebook14-native/build"
                self.assertEqual(writable(active, root, "output"), active)
                with self.assertRaises(ValueError):
                    guard(active, "output", forbid_active_repos=True)

    def test_battery_explicit_inputs(self):
        script = NATIVE / "drivers/integrations/battery/build_battery.py"
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            def _run_missing(env):
                return subprocess.run(
                    [sys.executable, "-B", script, "--out", work / "out"],
                    env=env, capture_output=True, text=True,
                )
            with ThreadPoolExecutor(max_workers=2) as pool:
                results = list(pool.map(_run_missing, ({}, {"BATTERY_KEXTS": str(work / "missing")})))
            for result in results:
                self.assertEqual(result.returncode, 2)
                self.assertIn("--kexts-dir or BATTERY_KEXTS", result.stderr)
                self.assertFalse((work / "out").exists())
            main = runpy.run_path(str(script))["main"]
            mock_out = work / "mock_out"
            for args, value in [([], tmp), (["--kexts-dir", tmp], "missing")]:
                with patch.dict(os.environ, BATTERY_KEXTS=value), \
                     patch.object(sys, "argv", ["build", "--out", str(mock_out), *args]), \
                     patch.object(Path, "glob", side_effect=AssertionError("implicit discovery")), \
                     patch.dict(main.__globals__, prepare=lambda out: Path(out).mkdir(parents=True, exist_ok=True),
                                source=lambda: work, inputs=lambda: work,
                                build=lambda *args: sys.exit(args[-1])):
                    with self.assertRaises(SystemExit) as stop:
                        main()
                    self.assertEqual({p.parent for p in stop.exception.code.values()}, {work.resolve()})

    def test_four_entry_commands(self):
        # Capture the first common probe at each entry, before any live checks.
        class Stop(BaseException):
            pass

        key = "pixel"
        src = TOOLS / probes.source_path(key)
        expected = probes.compile_command(src, Path("out"))[:-3]
        captured = {}

        def capture(entry, cmd):
            if Path(cmd[0]).name == probes.COMPILER and Path(cmd[-3]).name == src.name:
                captured[entry] = list(cmd[:-3])
                raise Stop
            if "-o" in cmd:
                out_idx = list(cmd).index("-o") + 1
                if out_idx < len(cmd):
                    out_p = Path(cmd[out_idx])
                    out_p.parent.mkdir(parents=True, exist_ok=True)
                    out_p.touch()
            return subprocess.CompletedProcess(cmd, 0, "", "")

        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            with patch.object(subprocess, "run", side_effect=lambda cmd, **kw: capture("baseline", cmd)):
                with self.assertRaises(Stop):
                    baseline.compile_probe(SUITE, baseline.FILES[key])
            with patch.dict(os.environ, HACKTION_PROBE_CACHE=str(root / "gate-cache")), \
                 patch.object(gate.tempfile, "mkdtemp", return_value=tmp), \
                 patch.object(gate, "run", side_effect=lambda *cmd: capture("gate", cmd)), \
                 patch.object(gate, "burst", side_effect=Stop):
                with self.assertRaises(Stop):
                    gate.live()
            cached = hack["_cached_native_probe"]
            with patch.dict(cached.__globals__, _probe_digest=lambda src: "test"), \
                 patch.object(subprocess, "run", side_effect=lambda cmd, **kw: capture("hacktion", cmd)):
                with self.assertRaises(Stop):
                    cached(src, root)
            cwd = Path.cwd()
            try:
                with patch.dict(os.environ, HACKTION_PROBE_CACHE=str(root / "verify-cache")), \
                     patch.object(sys, "argv", ["verify"]), \
                     patch.object(sys, "path", sys.path.copy()), \
                     patch.object(subprocess, "run", side_effect=lambda cmd, **kw: capture("verify", cmd)), \
                     patch.object(subprocess, "check_output", side_effect=Stop):
                    os.environ.pop("OUT_DIR", None)
                    with self.assertRaises(Stop):
                        runpy.run_path(str(TOOLS / "verify.py"), run_name="__main__")
            finally:
                os.chdir(cwd)
        self.assertEqual(captured, {k: expected for k in ("hacktion", "baseline", "gate", "verify")})

    def test_pacing(self):
        legacy = "source: vblank interrupt, pipe A active, mode 120.00 Hz\nfallbacks to polling 0"
        for raw in (legacy, "source=vblank_interrupt pipe=A mode_hz=120 polling=0",
                    '{"source":"vblank interrupt","pipe":"A","hz":120,"polling":0}'):
            self.assertEqual(gate.parse_pacing(raw)[0], "PASS")
        for raw in (legacy + "\npolling=2", legacy + "\nhz=60", legacy.replace("120", "60"), legacy.replace("pipe A", "pipe B")):
            self.assertEqual(gate.parse_pacing(raw)[0], "FAIL")
        for raw in (None, "", "{", "unrecognized", legacy.splitlines()[0], legacy.replace("120.00", "..")):
            state, info = gate.parse_pacing(raw)
            self.assertEqual(state, "UNVERIFIED")
            self.assertIn("error", info)
