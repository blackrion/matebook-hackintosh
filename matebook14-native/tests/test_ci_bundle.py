import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "matebook14-native/tools"))
from hacktion_lib import ci_bundle
sys.path.pop(0)


def write(path, data=b"fixture"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class BundleTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="ci bundle ")
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.raw = self.base / "raw"
        self.out = self.base / "out"
        self.bundle = self.raw / "userspace-ci-bundle/NVMTLDriver.bundle"
        write(self.bundle / "Contents/Info.plist", b"<plist/>")
        self.mac = self.bundle / "Contents/MacOS"
        for name in ("NVMTLDriver", "libnvmtl_translate.dylib", "nvmtl-air-dis"):
            write(self.mac / name)
        write(self.raw / "kexts-ci-bundle/Test.kext/Contents/MacOS/Test")

    def stage(self, paths):
        for artifact in self.raw.iterdir():
            lines = [f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(artifact)}\n"
                     for p in artifact.rglob("*") if p.is_file()]
            (artifact / "SHA256SUMS.txt").write_text("".join(lines))
        return ci_bundle._stage_ci_artifacts(self.raw, self.out, air_runtime_paths=paths)

    def test_hydrate_before_hashing(self):
        source = self.base / "prebuilt/air-runtime"
        write(source / "libzstd.1.dylib")
        write(self.base / "real-llvm")
        (source / "libLLVM.dylib").symlink_to(self.base / "real-llvm")
        write(source.parent / "air-runtime-licenses/LICENSE")
        signed = []
        run = subprocess.run

        def sign(cmd, **kwargs):
            if Path(cmd[0]).name != "codesign":
                return run(cmd, **kwargs)
            self.assertEqual(cmd[1:4], ["-f", "-s", "-"])
            target = Path(cmd[-1])
            signed.append(target.name)
            if target.is_file():
                target.write_bytes(target.read_bytes() + b"-signed")
            else:
                write(target / "Contents/_CodeSignature/CodeResources")
            return subprocess.CompletedProcess(cmd, 0)

        with patch.object(subprocess, "run", side_effect=sign):
            summary = self.stage([self.base / "absent", source])
        self.assertEqual(summary["air_runtime_status"], "hydrated")
        self.assertEqual(signed, ["libLLVM.dylib", "libzstd.1.dylib", "libnvmtl_translate.dylib",
                                  "nvmtl-air-dis", "NVMTLDriver", "NVMTLDriver.bundle"])
        contents = self.out / "GPUBundles/NVMTLDriver.bundle/Contents"
        for name in ("libLLVM.dylib", "libzstd.1.dylib"):
            file = contents / "MacOS/air-runtime" / name
            self.assertFalse(file.is_symlink())
            self.assertEqual(file.read_bytes(), b"fixture-signed")
            self.assertIn(str(file.relative_to(self.out)), Path(summary["manifest"]).read_text())
        self.assertEqual((self.base / "real-llvm").read_bytes(), b"fixture")
        self.assertTrue((contents / "Resources/air-runtime/LICENSE").is_file())
        self.assertEqual(ci_bundle._verify_sha256_manifest(self.out), 9)

    def test_missing(self):
        self.assertEqual(self.stage([])["air_runtime_status"], "missing")
        self.assertEqual(ci_bundle._verify_sha256_manifest(self.out), 5)

    def test_bundled(self):
        write(self.mac / "air-runtime/libLLVM.dylib")
        self.assertEqual(self.stage([])["air_runtime_status"], "bundled")

    def test_stages_nvmtl_vt_dylibs(self):
        for name in ("libavcodec.63.dylib", "libavutil.61.dylib", "libintelxeav1dec.dylib", "libintelxevenc.dylib"):
            write(self.raw / "userspace-ci-bundle/nvmtl" / name, f"vt-{name}".encode())
        summary = self.stage([])
        self.assertIn("GPUBundles/nvmtl", summary["userspace"])
        for name in ("libavcodec.63.dylib", "libavutil.61.dylib", "libintelxeav1dec.dylib", "libintelxevenc.dylib"):
            staged = self.out / "GPUBundles/nvmtl" / name
            self.assertTrue(staged.is_file())
            self.assertEqual(staged.read_bytes(), f"vt-{name}".encode())
        self.assertEqual(ci_bundle._verify_sha256_manifest(self.out), 9)

    def test_failed_signing_preserves_previous_output(self):
        source = self.base / "air-runtime"
        write(source / "libLLVM.dylib")
        write(self.out / "previous")
        run = subprocess.run

        def refuse(cmd, **kwargs):
            if Path(cmd[0]).name == "codesign":
                raise subprocess.CalledProcessError(1, cmd)
            return run(cmd, **kwargs)

        with patch.object(subprocess, "run", side_effect=refuse):
            with self.assertRaises(subprocess.CalledProcessError):
                self.stage([source])
        self.assertEqual((self.out / "previous").read_bytes(), b"fixture")
        self.assertFalse(list(self.base.glob(".out-stage-*")))

    def test_installer_refuses_missing_or_empty_llvm(self):
        script = (ROOT / "intelxe-mtl/user/tools/install-plugin.sh").read_text()
        body = script[script.index("bundle() {"):script.index('\ncase "${1:-}"')]
        target = self.base / "installed"
        write(target / "marker")
        command = 'set -eu\nH=$1; P=$2\n' + body + '\nbundle "$3"'
        llvm = self.mac / "air-runtime/libLLVM.dylib"
        for empty in (False, True):
            if empty:
                write(llvm, b"")
            result = subprocess.run(["/bin/bash", "-c", command, "test", self.base, target, self.bundle],
                                    env={"PATH": ""}, cwd=self.base, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(f"REFUSED: missing required runtime file {llvm}", result.stderr)
            self.assertEqual((target / "marker").read_bytes(), b"fixture")
