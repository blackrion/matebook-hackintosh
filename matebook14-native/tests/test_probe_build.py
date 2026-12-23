"""Offline build contracts. All generated binaries and fixtures are temporary."""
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
            src = work / probes.source_path("startup").name
            for key in ("startup", "pixel"):
                shutil.copy(TOOLS / probes.source_path(key), work)
            header = work / "common.h"
            shutil.copy(SUITE / header.name, header)

            def build():
                rc, exe = hack["_cached_native_probe"](src, work / "cache")
                self.assertEqual(rc, 0)
                self.assertTrue(os.access(exe, os.X_OK))
                return exe

            first = build()
            stamp = first.stat().st_mtime_ns
            self.assertEqual(build(), first)
            self.assertEqual(first.stat().st_mtime_ns, stamp)
            pixel_before = hack["_probe_digest"](work / probes.source_path("pixel").name)
            header.write_text(header.read_text() + "\n// local header change\n")
            self.assertNotEqual(pixel_before, hack["_probe_digest"](work / probes.source_path("pixel").name))
            second = build()
            self.assertNotEqual(first, second)
            with patch.object(probes, "FLAGS", (*probes.FLAGS, "-DTEST_INPUT=1")):
                self.assertNotEqual(second, build())
            with patch.object(probes, "FRAMEWORKS", (*probes.FRAMEWORKS, "Foundation")):
                self.assertNotEqual(second, build())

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
            for env in ({}, {"BATTERY_KEXTS": str(work / "missing")}):
                result = subprocess.run([sys.executable, "-B", script, "--out", work / "out"],
                                        env=env, capture_output=True, text=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn("--kexts-dir or BATTERY_KEXTS", result.stderr)
                self.assertFalse((work / "out").exists())
            main = runpy.run_path(str(script))["main"]
            for args, value in [([], tmp), (["--kexts-dir", tmp], "missing")]:
                with patch.dict(os.environ, BATTERY_KEXTS=value), patch.object(sys, "argv", ["build", *args]), \
                     patch.object(Path, "glob", side_effect=AssertionError("implicit discovery")), \
                     patch.dict(main.__globals__, prepare=lambda out: None, source=lambda: work,
                                inputs=lambda: work, build=lambda *args: sys.exit(args[-1])):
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

        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            with patch.object(subprocess, "run", side_effect=lambda cmd, **kw: capture("baseline", cmd)):
                with self.assertRaises(Stop):
                    baseline.compile_probe(SUITE, baseline.FILES[key])
            with patch.object(gate.tempfile, "mkdtemp", return_value=tmp), \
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
                with patch.dict(os.environ), patch.object(sys, "argv", ["verify"]), \
                     patch.object(sys, "path", sys.path.copy()), \
                     patch.object(subprocess, "run", side_effect=lambda cmd, **kw: capture("verify", cmd)), \
                     patch.object(subprocess, "check_output", side_effect=Stop):
                    os.environ.pop("OUT_DIR", None)
                    with self.assertRaises(Stop):
                        runpy.run_path(str(TOOLS / "verify.py"))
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
