"""Offline ANV bundle, workflow and per-process loader contracts. No GPU required."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
MESA = ROOT / "intelxe-mtl/mesa"
WORKFLOW = ROOT / ".github/workflows/mesa-anv.yml"
PIN = "f01e9b07a91f7e7ab730edfbb383b083f146067b"
SPEC = importlib.util.spec_from_file_location("anv_live", MESA / "anv_live.py")
live = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(live)


def workflow():
    try:
        import yaml
    except ImportError:
        # Apple's system Python lacks PyYAML. Keep offline discovery usable.
        if not shutil.which("ruby"):
            raise unittest.SkipTest("install PyYAML to parse Actions workflows")
        return json.loads(subprocess.check_output([
            "ruby", "-ryaml", "-rjson", "-e", "puts JSON.generate(YAML.safe_load(File.read(ARGV[0])))",
            WORKFLOW,
        ]))
    return yaml.safe_load(WORKFLOW.read_text())


# The same Mach-O tool interface as the installed 0.1.8 library. Assert the
# flags as well as the output so dropping --strict or -gU cannot pass silently.
MACHO = r'''#!/bin/sh
set -eu
case "${0##*/}" in
  file)
    [ "$1" = -b ]
    echo "Mach-O 64-bit dynamically linked shared library ${ARCH:-x86_64}" ;;
  codesign)
    [ "$1 $2" = "--verify --strict" ]
    exit "${BAD_SIGN:-0}" ;;
  otool)
    echo "$2:"
    id=/Library/GPUBundles/nvmtl/libvulkan_intel.dylib
    case "$1" in
      -D) echo "$id" ;;
      -L) for dep in "$id" /usr/lib/libSystem.B.dylib "${DEP:-@loader_path/fixture.dylib}"; do
            echo "  $dep (compatibility version 1.0.0, current version 1.0.0)"
          done ;;
      -l) echo "Load command 0"; echo " cmd LC_ID_DYLIB"
          if [ -n "${RPATH:-}" ]; then
            echo "Load command 1"; echo " cmd LC_RPATH"; echo " path $RPATH (offset 12)"
          fi ;;
      *) exit 2 ;;
    esac ;;
  nm)
    if [ "$1" = -U ]; then
      echo "00001234 t _anv_av1_brc_emit_huc_update"
      if [ -n "${BRC:-}" ]; then echo "00003456 t _anv_av1_brc_emit_huc_update"; fi
    else
      [ "$1" = -gU ]
      for func in vk_icdGetInstanceProcAddr vk_icdGetPhysicalDeviceProcAddr \
                  vk_icdNegotiateLoaderICDInterfaceVersion nvmtl_anv_device_recover_v1; do
        if [ "$func" != "${MISSING:-}" ]; then echo "00001234 T _$func"; fi
      done
      for func in attach cap dirty import vram_cap vram_stage wait; do
        echo "00001234 T _nvmtl_anv_surface_${func}_v1"
      done
    fi ;;
  strings)
    echo "Mesa 27.0.0-devel (git-${STAMP:-a3ad934832})"
    if [ -n "${UFENCE:-}" ]; then echo ANV_UFENCE; echo ANV_UFENCE_SPIN_US; fi ;;
  *) exit 2 ;;
esac
'''


class Pipeline(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(dir="/tmp", prefix="anv tests ")
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        for tool in ("file", "codesign", "otool", "nm", "strings"):
            (self.root / tool).write_text(MACHO)
            (self.root / tool).chmod(0o755)
        self.lib = self.root / 'test "copy".dylib'
        self.lib.write_bytes(b"signed test fixture")

    def invoke(self, script, *args, **variables):
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        env.pop("MESA_GIT_SHA1_OVERRIDE", None)
        env.update(variables)
        return subprocess.run([MESA / script, *args], env=env, capture_output=True, text=True, timeout=15)

    def test_strict_verify_and_opt_in_features(self):
        good = self.invoke("verify-anv.sh", self.lib)
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertIn(hashlib.sha256(self.lib.read_bytes()).hexdigest(), good.stdout)
        for flag in ("--expect-mtl-brc", "--expect-ufence"):
            self.assertNotEqual(self.invoke("verify-anv.sh", self.lib, flag).returncode, 0)
        result = self.invoke("verify-anv.sh", "--expect-git", PIN, "--expect-ufence", "--expect-mtl-brc",
                             self.lib, UFENCE="1", BRC="1", STAMP=PIN[:10])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_reject_invalid_images(self):
        for variables, message in (
            ({"BAD_SIGN": "1"}, "codesign --verify --strict"),
            ({"ARCH": "arm64"}, "x86_64"),
            ({"STAMP": "0000000000"}, "git stamp"),
            ({"RPATH": "/tmp/build"}, "LC_RPATH"),
            ({"MISSING": "nvmtl_anv_device_recover_v1"}, "missing exports"),
            ({"MISSING": "vk_icdGetInstanceProcAddr"}, "missing exports"),
        ):
            with self.subTest(variables=variables):
                bad = self.invoke("verify-anv.sh", self.lib, **variables)
                self.assertNotEqual(bad.returncode, 0)
                self.assertIn(message, bad.stderr)

    def test_reject_non_system_dependencies(self):
        for prefix in ("/usr/local/opt/llvm", "/opt/homebrew", "/tmp/build", "@rpath", "@loader_path/../lib"):
            with self.subTest(prefix=prefix):
                bad = self.invoke("verify-anv.sh", self.lib, DEP=prefix + "/libLLVM.dylib")
                self.assertNotEqual(bad.returncode, 0)
                self.assertIn("non-system dependency", bad.stderr)

    def test_invalid_builds_stop_before_fetch(self):
        out = self.root / "out"
        for args, message in (
            (["--variant", "unknown"], "invalid variant"),
            (["--variant", "baseline", "--with-ufence"], "only applies intelxe.diff"),
            (["--mesa-ref", "main"], PIN),
            (["--jobs", "0"], "positive"),
            (["--build-clc-only", "--with-mtl-brc"], "shared across variants"),
            (["--fetch-tools"], "requires --build-clc-only"),
            (["--typo"], "unknown argument"),
        ):
            with self.subTest(args=args):
                rejected = self.invoke("build-anv.sh", *args, out)
                self.assertNotEqual(rejected.returncode, 0)
                self.assertIn(message, rejected.stderr)
                self.assertFalse(out.exists())

    def test_dry_run_stages_an_isolated_manifest_without_loading_anything(self):
        result = self.invoke("test-anv-live.sh", "--dry-run", "--quick", "--ufence",
                             "--output-root", self.root, self.lib, UFENCE="1", VK_DRIVER_FILES="/tmp/stale.json")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        plan = json.loads(result.stdout)
        work = Path(plan["directory"])
        self.assertEqual(work.parent, self.root)
        self.assertEqual(json.loads((work / "summary.json").read_text()), plan)
        self.assertEqual(plan["status"], "dry-run")
        self.assertNotIn("pixel", plan)
        self.assertNotIn("media", plan)
        env = plan["environment"]
        candidate = Path(plan["candidate"])
        self.assertEqual(candidate, work / "nvmtl/libvulkan_intel.dylib")
        self.assertFalse(candidate.samefile(self.lib))
        self.assertEqual(candidate.read_bytes(), self.lib.read_bytes())
        self.assertEqual(env["DYLD_LIBRARY_PATH"], str(candidate.parent))
        for name in ("NVMTL_PROCESS_ENV", "ANV_UFENCE", "DYLD_PRINT_LIBRARIES"):
            self.assertEqual(env[name], "1")
        for name in ("NVMTL_ICD_LIB", "INTELXE_VK_ICD", "INTELXE_ANV"):
            self.assertEqual(env[name], str(candidate))
        icd = Path(plan["icd"])
        self.assertEqual(icd.parent, work)
        self.assertEqual(env["VK_DRIVER_FILES"], str(icd))
        self.assertEqual(env["VK_ICD_FILENAMES"], str(icd))
        self.assertEqual(json.loads(icd.read_text())["ICD"]["library_path"], str(candidate))
        self.assertNotIn("/Library/", json.dumps(env))

    def test_dry_run_cannot_hide_verification_failure(self):
        bad = self.invoke("test-anv-live.sh", "--dry-run", "--output-root", self.root, self.lib, BAD_SIGN="1")
        self.assertNotEqual(bad.returncode, 0)
        self.assertEqual(json.loads(bad.stdout)["status"], "failed")
        self.assertIn("codesign --verify --strict", json.loads(bad.stdout)["error"])
        self.assertFalse(list(self.root.rglob("intelxe_icd.json")))

    def test_dyld_requires_one_exact_image_and_matching_bytes(self):
        path = self.root / live.ANV
        shutil.copyfile(self.lib, path)
        sha = live.digest(path)
        image = f"dyld[7]: <ABC> {path}\n"
        old = f"dyld[7]: {live.INSTALLED / live.ANV}\n"
        self.assertEqual(live.check_image(image, path, sha), 7)
        for log in ("", str(path), old, image + old, image + image):
            with self.subTest(log=log), self.assertRaises(RuntimeError):
                live.check_image(log, path, sha)
        path.write_bytes(b"changed after verify")
        with self.assertRaisesRegex(RuntimeError, "SHA256"):
            live.check_image(image, path, sha)

    def test_external_vt_stack_cannot_replace_the_selected_anv(self):
        stage, original = self.root / "stage", self.root / "original"
        stage.mkdir()
        original.mkdir()
        (original / live.ANV).write_bytes(b"wrong driver")
        (stage / live.ANV).write_bytes(b"selected driver")
        for name in (*live.VT_LIBS, *live.VT_TOOLS, "SHA256SUMS"):
            (original / name).write_text(name)
        live.stage_vt(self.root, stage, original)
        self.assertEqual((stage / live.ANV).read_bytes(), b"selected driver")
        for name in (*live.VT_LIBS, *live.VT_TOOLS, "SHA256SUMS"):
            self.assertEqual((stage / name).read_text(), name)
            self.assertFalse((stage / name).samefile(original / name))

    def test_media_gate_checks_staged_anv_not_the_installed_copy(self):
        gate = live.module("media_fixture", live.VT / "tests/mtl_media_gate.py")
        stage = self.root / "stack"
        stage.mkdir()
        candidate = stage / live.ANV
        shutil.copyfile(self.lib, candidate)

        def vtencq(cmd, *, env, stdout, **kwargs):
            self.assertEqual(cmd[0], stage / "vtencq")
            self.assertEqual(env["DYLD_PRINT_LIBRARIES"], "1")
            self.assertEqual(env["DYLD_LIBRARY_PATH"], str(stage))
            self.assertEqual(env["INTELXE_ANV"], str(candidate))
            for name in ("libintelxevenc.dylib", "libavcodec.63.dylib", "libavutil.61.dylib", live.ANV):
                print(f"dyld[8]: {stage / name}", file=stdout)
            return subprocess.CompletedProcess(cmd, 0)

        def exercise(probe):
            text, _ = probe.run("enc-test", ["./vtencq"])
            gate.check_images(text, stage, "libintelxevenc")
            probe.report.update(status="passed", seconds=0, sha256={"libvulkan_intel": live.digest(candidate)})
            return 0

        report = {"sha256": live.digest(candidate)}
        args = SimpleNamespace(vt_stack=stage, quick=True)
        with mock.patch.object(live, "module", return_value=gate), mock.patch.object(live, "stage_vt"), \
                mock.patch.object(gate.subprocess, "run", side_effect=vtencq), \
                mock.patch.object(gate.Gate, "execute", exercise), mock.patch.object(shutil, "which", return_value="ffmpeg"):
            self.assertEqual(live.media(self.root, candidate, {"INTELXE_ANV": str(candidate)}, args, report), 0)
        self.assertEqual(report["media"]["verified_pids"], {"enc-test": 8})


class Actions(unittest.TestCase):
    def test_workflow_boundaries(self):
        config = workflow()
        self.assertEqual(config["permissions"], {"contents": "read"})
        self.assertEqual(set(config["on"]), {"push", "workflow_dispatch"})
        self.assertEqual(config["on"]["push"], {"branches": ["main"], "paths": [
            "intelxe-mtl/mesa/**", ".github/workflows/mesa-anv.yml"]})
        inputs = config["on"]["workflow_dispatch"]["inputs"]
        self.assertEqual(inputs["mesa_ref"]["default"], PIN)
        for key in ("with_release_fixes", "with_ufence", "with_mtl_brc"):
            self.assertIs(inputs[key]["default"], True)
            self.assertEqual(inputs[key]["type"], "boolean")
        job, = config["jobs"].values()
        self.assertEqual(job["runs-on"], "macos-26-intel")
        self.assertNotIn("permissions", job)
        steps = job["steps"]
        self.assertFalse(steps[0]["with"]["persist-credentials"])
        for step in steps:
            if "uses" in step:
                self.assertRegex(step["uses"], r"^actions/[\w-]+@[a-f0-9]{40}$")
            if "run" in step:
                self.assertNotIn("$" + "{{", step["run"])
                self.assertNotRegex(step["run"], r"\bsudo\b|git push|brew install")
                subprocess.run(["bash", "-n"], input=step["run"], text=True, check=True)
        source, clc = [s for s in steps if s.get("uses", "").startswith("actions/cache@")]
        for step in (source, clc):
            self.assertIn("env.MESA_REF", step["with"]["key"])
            self.assertNotIn("restore-keys", step["with"])
        self.assertTrue(source["with"]["path"].endswith("/mesa.git"))
        self.assertTrue(clc["with"]["path"].endswith("/clc"))
        for key in ("steps.host.outputs.llvm", "runner.arch", "hashFiles(", "anv_tools.py", "build-anv.sh"):
            self.assertIn(key, clc["with"]["key"])
        warm = next(s for s in steps if "--build-clc-only" in s.get("run", ""))
        self.assertEqual(warm["if"], f"steps.{clc['id']}.outputs.cache-hit != 'true'")
        self.assertIn("--fetch-tools", warm["run"])
        self.assertTrue(steps[-1]["uses"].startswith("actions/upload-artifact@"))
        bundle = steps[-1]["with"]
        self.assertEqual(bundle["name"], "mesa-anv-bundle")
        self.assertEqual(bundle["if-no-files-found"], "error")
        self.assertEqual({Path(p).name for p in bundle["path"].splitlines()},
                         {live.ANV, "intelxe_icd.json", "build-meta.json", "SHA256SUMS.txt"})

    def test_workflow_executes_all_four_flag_combinations(self):
        steps = workflow()["jobs"]["anv"]["steps"]
        commands = [s["run"] for s in steps if re.search(
            r"build-anv\.sh|verify-anv\.sh|run_mtl_brc\.py", s.get("run", "")) and "--build-clc-only" not in s["run"]]
        self.assertEqual(len(commands), 3)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            scripts = root / "intelxe-mtl/mesa"
            scripts.mkdir(parents=True)
            for name in ("build-anv.sh", "verify-anv.sh"):
                path = scripts / name
                path.write_text('#!/bin/bash\necho "$0 $*"\n')
                path.chmod(0o755)
            bundle = root / "mesa-anv/bundle"
            bundle.mkdir(parents=True)
            (bundle / "SHA256SUMS.txt").write_text("")  # never used outside the stubbed steps
            prefix = 'function shasum() { :; }\nfunction python3() { echo "$@"; }\n'
            for relfix in ("true", "false"):
                for ufence in ("true", "false"):
                    for brc in ("true", "false"):
                        env = dict(os.environ, RUNNER_TEMP=tmp, MESA_REF=PIN,
                                   WITH_RELEASE_FIXES=relfix, WITH_UFENCE=ufence, WITH_MTL_BRC=brc)
                        out = [subprocess.check_output(["bash", "-c", prefix + cmd], cwd=root, env=env, text=True)
                               for cmd in commands]
                        self.assertIn(PIN, out[0])
                        self.assertEqual("--with-release-fixes" in out[0], relfix == "true")
                        for flag, enabled in (("ufence", ufence), ("mtl-brc", brc)):
                            self.assertEqual("--with-" + flag in out[0], enabled == "true")
                            self.assertEqual("--expect-" + flag in out[1], enabled == "true")
                        self.assertIn("run_mtl_brc.py", out[2])
                        self.assertEqual("--baseline" in out[2], brc == "false")


if __name__ == "__main__":
    unittest.main()
