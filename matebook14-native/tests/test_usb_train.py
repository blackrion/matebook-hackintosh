"""Offline USB staging tests. Every external command is simulated."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from hacktion_lib import usb_train as train

UUID = "ABCD1234-ABCD-1234-ABCD-123456789012"
KERNEL = "654321AB-1234-ABCD-1234-000011112222"
OC_OK = b"OpenCore version 1.0.8!\nCompleted validating. No issues found.\n"


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def package(path, bid, content):
    meta = dict(CFBundleIdentifier=bid, CFBundleExecutable=path.stem)
    write(path / "Contents/Info.plist", plistlib.dumps(meta))
    exe = path / "Contents/MacOS" / path.stem
    write(exe, content)
    exe.chmod(0o755)


def snapshot(root):
    return {str(p.relative_to(root)): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def config():
    args = ["-keepsyms", *train.PREREQUISITES, "hcboost=0", *train.S0IX, "intelxe_surfvram=2"]
    entries = [dict(BundlePath=f"{k}.kext", Enabled=True, ExecutablePath=f"Contents/MacOS/{k}",
                    PlistPath="Contents/Info.plist") for k in train.USB_KEXTS]
    return {"NVRAM": {"Add": {train.GUID: {"boot-args": " ".join(args), "other": b"preserve"}},
                      "Delete": {train.GUID: ["boot-args"]}}, "Kernel": {"Add": entries}}


class Train(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=train.scratch_parent())
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        env = patch.dict(os.environ, TMPDIR=str(self.base))
        env.start()
        self.addCleanup(env.stop)
        self.usb = self.base / "Volumes/Test USB"
        self.oc = self.usb / "EFI/OC"
        self.ci = self.base / "run-test"
        self.output = self.base / "published"
        self.source = plistlib.dumps(config())
        write(self.oc / "config.plist", self.source)
        for name, bid in train.KEXTS.items():
            package(self.ci / "kexts" / f"{name}.kext", bid, b"candidate")
            if name in train.USB_KEXTS:
                package(self.oc / "Kexts" / f"{name}.kext", bid, b"previous")
        package(self.ci / train.PLUGIN, "com.nullmoth.NVMTLDriver", b"gpu")
        self.mac = self.ci / train.PLUGIN / "Contents/MacOS"
        for name in ("nvmtl-air-dis", "libnvmtl_translate.dylib", "air-runtime/libLLVM.dylib",
                     "air-runtime/libzstd.1.dylib"):
            write(self.mac / name, b"runtime")
        write(self.ci / "vulkan/lib/driver.dylib", b"userland")
        self.manifest = self.ci / train.MANIFEST
        self.digest = self.make_manifest()
        self.start = snapshot(self.usb)
        self.part = dict(DeviceIdentifier="disk4s1", DeviceNode="/dev/disk4s1", ParentWholeDisk="disk4",
                         DiskUUID=UUID, Content="EFI", FilesystemType="msdos", BusProtocol="USB",
                         Internal=False, WholeDisk=False, MountPoint=str(self.usb))
        self.parent = dict(DeviceIdentifier="disk4", Content="GUID_partition_scheme", BusProtocol="USB",
                           Internal=False, WholeDisk=True, VirtualOrPhysical="Physical")
        self.probes = []
        self.configs = []
        self.fail_tool = None
        self.oc_output = OC_OK
        self.kc = KERNEL.encode()
        self.mount_id = UUID
        self.hook = None
        for obj, name, value in ((train, "MOUNTS", self.usb.parent), (subprocess, "run", self.run_command)):
            handle = patch.object(obj, name, value)
            handle.start()
            self.addCleanup(handle.stop)

    def make_manifest(self):
        text = "".join(f"{train.digest(b)}  {p}\n" for p, b in sorted(snapshot(self.ci).items())
                       if p != train.MANIFEST)
        self.manifest.write_text(text)
        return train.digest(text.encode())

    def run_command(self, cmd, **kwargs):
        self.assertFalse(kwargs.get("shell"))
        self.probes.append(cmd)
        if self.hook:
            self.hook(cmd)
        tool = Path(cmd[0]).name
        if tool == "diskutil":
            self.assertEqual(cmd[1:3], ["info", "-plist"])
            self.assertIn(cmd[-1], ("disk4", "disk4s1", str(self.usb), "disk0s5"))
            row = self.parent if cmd[-1] == "disk4" else self.part
            if cmd[-1] == str(self.usb):
                row = dict(row, DiskUUID=self.mount_id)
            out = plistlib.dumps(row)
        elif tool == "codesign":
            self.assertEqual(cmd[1:-1], ["--verify", "--deep", "--strict"])
            self.assertTrue(Path(cmd[-1]).is_relative_to(self.base))
            out = b""
        elif tool in ("ocvalidate", "plutil"):
            if tool == "plutil":
                self.assertEqual(cmd[1:-1], ["-lint"])
            path = Path(cmd[-1])
            self.assertFalse(path.is_relative_to(self.usb))
            self.assertFalse(path.is_relative_to(self.ci))
            self.assertTrue(path.is_relative_to(train.TMP))
            if tool == "ocvalidate":
                self.configs.append(plistlib.loads(path.read_bytes()))
            out = self.oc_output
        elif tool == "sysctl":
            self.assertEqual(cmd[1:], ["-n", "kern.uuid"])
            out = KERNEL.encode()
        elif tool == "kmutil":
            self.assertEqual(cmd[1:], ["inspect", "--show-kernel-uuid-only", "--boot-path",
                                       "/System/Library/KernelCollections/BootKernelExtensions.kc"])
            out = self.kc
        else:
            self.fail(f"unexpected subprocess {cmd!r}")
        if self.fail_tool in (tool, Path(cmd[-1]).name):
            return subprocess.CompletedProcess(cmd, 1, b"", b"refused by test")
        return subprocess.CompletedProcess(cmd, 0, out, b"")

    def invoke(self, *options, device="disk4s1"):
        self.probes.clear()
        out = io.StringIO()
        args = ["--bundle", str(self.ci), "--target", device, *map(str, options)]
        with redirect_stdout(out), redirect_stderr(out):
            try:
                rc = train.main(args)
            except SystemExit as exc:
                rc = exc.code
        self.log = out.getvalue()
        return rc

    def stage(self, *options):
        return self.invoke("--stage-dir", self.output, "--manifest-sha256", self.digest, *options)

    def tools(self):
        return [Path(p[0]).name for p in self.probes]

    def test_dry_by_default_never_inspects_kc_or_publishes(self):
        original = snapshot(self.ci)
        for options in ((), ("--dry-run", "--stage", "psr1")):
            self.assertEqual(self.invoke(*options), 0, self.log)
            self.assertIn("DRY-RUN", self.log)
            self.assertNotIn("kmutil", self.tools())
            self.assertEqual(self.tools().count("codesign"), 11)
            self.assertEqual(self.tools()[-2:], ["plutil", "ocvalidate"])
        self.assertEqual(snapshot(self.ci), original)
        self.assertEqual(snapshot(self.usb), self.start)
        self.assertFalse(self.output.exists())

    def test_unsigned_kext_blocks_before_any_config_copy(self):
        self.fail_tool = "IntelXe.kext"
        self.assertEqual(self.stage(), 1)
        self.assertIn("packages=5/6", self.log)
        self.assertIn("IntelXe.kext", self.log)
        self.assertNotIn("plutil", self.tools())
        self.assertNotIn("kmutil", self.tools())
        self.assertFalse(self.output.exists())
        self.assertEqual(snapshot(self.usb), self.start)

    def test_manifest_coverage_duplicate_traversal_and_pinning(self):
        raw = self.manifest.read_bytes()
        for content in (b"", raw + raw.splitlines()[0] + b"\n", raw.split(b"\n", 1)[1],
                        b"x" * 64 + b"  test\n", b"0" * 64 + b"  ../bad\n",
                        b"0" * 64 + b"  /etc/test\n", b"0" * 64 + b"  a//b\n"):
            self.manifest.write_bytes(content)
            self.assertEqual(self.invoke(), 1)
            self.assertNotIn("codesign", self.tools())
        self.manifest.write_bytes(raw)
        self.assertEqual(self.invoke("--manifest-sha256", "0" * 64), 1)
        (self.mac / "NVMTLDriver").write_bytes(b"tampered")
        self.assertEqual(self.invoke(), 1)
        self.assertIn("SHA-256 mismatch", self.log)
        self.assertNotIn("codesign", self.tools())

    def test_unlisted_symlinks_hardlinks_and_special_files(self):
        for name in ("file", "directory", "dangling", "hard", "fifo"):
            path = self.ci / name
            if name == "fifo":
                os.mkfifo(path)
            elif name == "hard":
                os.link(self.mac / "NVMTLDriver", path)
            else:
                path.symlink_to({"file": self.manifest, "directory": self.base,
                                 "dangling": self.base / "absent"}[name])
            with self.subTest(name=name):
                self.assertEqual(self.invoke(), 1)
                self.assertNotIn("codesign", self.tools())
                self.assertIn("link", self.log)
            path.unlink()
        alias = self.base / "alias"
        alias.symlink_to(self.base)
        self.ci = alias / self.ci.name
        self.assertEqual(self.invoke(), 1)
        self.assertNotIn("codesign", self.tools())

    def test_manifest_cannot_authorize_empty_runtime_or_swapped_identity(self):
        llvm = self.mac / "air-runtime/libLLVM.dylib"
        llvm.write_bytes(b"")
        self.make_manifest()
        self.assertEqual(self.invoke(), 1)
        self.assertIn("air-runtime", self.log)
        self.assertNotIn("codesign", self.tools())
        llvm.write_bytes(b"runtime")
        (self.mac / "air-runtime/libzstd.1.dylib").unlink()
        self.make_manifest()
        self.assertEqual(self.invoke(), 1)
        self.assertIn("libzstd.1.dylib", self.log)
        write(self.mac / "air-runtime/libzstd.1.dylib", b"runtime")
        package(self.ci / "kexts/FLMHPlatform.kext", "wrong", b"candidate")
        self.make_manifest()
        self.assertEqual(self.invoke(), 1)
        self.assertIn("identity", self.log)

    def test_protected_identifiers_refused_before_disk_probe(self):
        for device in ("disk0s1", "/dev/disk0s1", "disk00s1", "disk0s2", "disk4", "../disk4s1",
                       "/dev/rdisk4s1", "disk4s1\n", "--help", "disk4s0", "disk4s01", "disk4s1;echo"):
            for options in ((), ("--allow-internal-disk0s5",)):
                self.assertNotEqual(self.invoke(*options, device=device), 0)
                self.assertEqual(self.probes, [])
        self.assertEqual(self.invoke(device="disk0s5"), 1)
        self.assertEqual(self.probes, [])

    def test_disk0s5_exception_is_metadata_only(self):
        self.part.update(DeviceIdentifier="disk0s5", DeviceNode="/dev/disk0s5", ParentWholeDisk="disk0",
                         VolumeName="OC_ESP", Internal=True, BusProtocol="PCI-Express")
        flag = "--allow-internal-disk0s5"
        self.assertEqual(self.invoke(flag, device="disk0s5"), 0, self.log)
        self.assertEqual(self.tools().count("diskutil"), 1)
        self.assertFalse(self.configs)
        self.assertEqual(self.invoke(flag, "--stage-dir", self.output, "--manifest-sha256", self.digest,
                                     device="disk0s5"), 2)
        self.assertFalse(self.probes)
        self.part["VolumeName"] = "EFI"
        self.assertEqual(self.invoke(flag, device="disk0s5"), 1)

    def test_mismatched_or_ambiguous_partition_parent_and_mount(self):
        for row, change in (
            (self.part, dict(BusProtocol="NVMe")), (self.part, dict(Internal=True)),
            (self.part, dict(Internal=0)), (self.part, dict(DeviceLocation="Internal")),
            (self.part, dict(DeviceIdentifier="disk0s1")), (self.part, dict(ParentWholeDisk="disk0")),
            (self.part, dict(WholeDisk=True)), (self.part, dict(Content="Apple_APFS")),
            (self.part, dict(FilesystemType="apfs")), (self.part, dict(DiskUUID="missing")),
            (self.part, dict(MountPoint="/")), (self.parent, dict(Internal=True)),
            (self.parent, dict(BusProtocol="Virtual")), (self.parent, dict(VirtualOrPhysical="Virtual")),
            (self.parent, dict(DeviceIdentifier="disk0")), (self.parent, dict(WholeDisk=False)),
        ):
            with self.subTest(change=change), patch.dict(row, change):
                self.assertEqual(self.invoke(), 1)
                self.assertNotIn("codesign", self.tools())
        self.mount_id = KERNEL
        self.assertEqual(self.invoke(), 1)
        self.assertIn("disagree", self.log)

    def test_unmounted_requires_explicit_copy_and_cannot_stage(self):
        self.part["MountPoint"] = ""
        copy = self.base / "base.plist"
        write(copy, self.source)
        self.assertEqual(self.invoke(), 1)
        self.assertEqual(self.invoke("--config", copy), 0, self.log)
        self.assertEqual(self.stage("--config", copy), 2)
        self.assertEqual(self.stage(), 1)
        self.assertNotIn("kmutil", self.tools())
        self.assertFalse(self.output.exists())
        self.assertEqual(copy.read_bytes(), self.source)

    def test_exact_ladder_only_replaces_managed_keys_and_keeps_s0ix_tail(self):
        original = config()
        train.boot(original)["boot-args"] += " intelxefb_psr=1 intelxefb_psr=0 intelxefb_dc=6 flmhpmmerge=1"
        old = deepcopy(original)
        expected = {"baseline": (0, 0, 0), "psr1": (1, 0, 0), "psr2": (2, 0, 0), "dc5": (2, 5, 0),
                    "dc6": (2, 6, 0), "vrr": (2, 6, 1), "hwpmerge": (2, 6, 1)}
        self.assertEqual(list(train.LADDER), list(expected))
        for stage, (psr, dc, vrr) in expected.items():
            edited = train.overlay(original, stage)
            args = train.boot(edited)["boot-args"].split()
            wanted = [f"intelxefb_psr={psr}", f"intelxefb_dc={dc}", f"intelxefb_vrr={vrr}"]
            if stage == "hwpmerge":
                wanted.append("flmhpmmerge=1")
            self.assertEqual(args, ["-keepsyms", *train.PREREQUISITES, "hcboost=0", "intelxe_surfvram=2",
                                    *wanted, *train.S0IX])
            self.assertEqual(train.overlay(edited, stage), edited)
            train.boot(edited)["boot-args"] = train.boot(old)["boot-args"]
            self.assertEqual(edited, old)
            self.assertEqual(original, old)
        copy = self.base / "offline.plist"
        write(copy, self.source)
        with redirect_stdout(io.StringIO()):
            self.assertEqual(train.main(["--check-ladder", str(copy)]), 0)
        self.assertEqual(self.tools(), ["plutil", "ocvalidate"] * 7)
        self.assertEqual(self.configs, [train.overlay(config(), stage) for stage in expected])
        self.assertEqual(copy.read_bytes(), self.source)

    def test_conflicting_sleep_flags_missing_prerequisites_and_stage_jump(self):
        for edit in ("-s0ixl12noclkpm", "intelxefb_dmc=1", "intelxefb_bpc10=1", "-flmhpm"):
            obj = config()
            train.boot(obj)["boot-args"] = train.boot(obj)["boot-args"].replace(edit, "")
            write(self.oc / "config.plist", plistlib.dumps(obj))
            self.assertEqual(self.invoke(), 1)
            self.assertNotIn("ocvalidate", self.tools())
        write(self.oc / "config.plist", self.source)
        self.assertEqual(self.invoke("--stage", "dc6"), 1)
        self.assertIn("previous stage dc5", self.log)
        for stage, following in zip(train.LADDER, list(train.LADDER)[1:]):
            train.check_base(train.overlay(config(), stage), following)
        obj = config()
        obj["Kernel"]["Add"][0]["Enabled"] = False
        with self.assertRaises(ValueError):
            train.check_base(obj, "baseline")

    def test_config_and_boot_checks_fail_closed(self):
        for failure in ("plutil", "ocvalidate", "kmutil", "sysctl", "diskutil", "nvmtl-air-dis", "driver.dylib"):
            self.fail_tool = failure
            self.assertEqual(self.stage(), 1)
            self.assertIn("BLOCKED", self.log)
            self.assertFalse(self.output.exists())
        self.fail_tool = None
        for output in (b"", b"OpenCore version 1.0.8!", b"OpenCore version 1.0.7! No issues found."):
            self.oc_output = output
            self.assertEqual(self.stage(), 1)
            self.assertNotIn("kmutil", self.tools())
        self.oc_output = OC_OK
        for output in (b"", UUID.encode(), KERNEL.encode() * 2):
            self.kc = output
            self.assertEqual(self.stage(), 1)
            self.assertFalse(self.output.exists())
        self.assertEqual(snapshot(self.usb), self.start)

    def test_windows_directory_and_redirected_kext_abort(self):
        (self.usb / "EFI/Microsoft").mkdir()
        self.assertEqual(self.stage(), 1)
        self.assertNotIn("kmutil", self.tools())
        (self.usb / "EFI/Microsoft").rmdir()
        (self.oc / "Kexts/IntelXe.kext/link").symlink_to(self.ci)
        self.assertEqual(self.stage(), 1)
        self.assertIn("symlink", self.log)
        self.assertFalse(self.output.exists())

    def test_staging_cannot_overwrite_or_publish_into_system_or_input(self):
        self.assertEqual(self.invoke("--stage-dir", self.output), 2)
        self.assertEqual(self.stage("--dry-run"), 2)
        self.output.mkdir()
        marker = self.output / "existing"
        write(marker, b"KEEP")
        link = self.base / "other"
        link.symlink_to(self.output)
        for out in (self.output, self.ci / "nested", link / "redirected", Path("/Library/Extensions/stage"),
                    Path("/Volumes/EFI/EFI/OC"), self.oc / "not-an-output", self.base / "../other"):
            with self.subTest(path=out), self.assertRaises(ValueError):
                train.stage_destination(out, self.ci)
        self.assertEqual(self.stage(), 1)
        self.assertNotIn("kmutil", self.tools())
        self.assertEqual(marker.read_bytes(), b"KEEP")
        self.assertFalse((link / "redirected").exists())

    def test_offline_publish_rollback_hashes_and_read_only_sources(self):
        original = snapshot(self.ci)
        self.assertEqual(self.stage("--stage", "psr1"), 0, self.log)
        self.assertEqual(self.tools().count("kmutil"), 1)
        self.assertGreaterEqual(self.tools().count("diskutil"), 9)
        self.assertEqual(self.output.stat().st_mode & 0o777, 0o700)
        rollback = json.loads((self.output / "rollback.json").read_bytes())
        self.assertEqual(rollback["partition_uuid"], UUID)
        self.assertEqual(rollback["boot_kernel_uuid"], KERNEL.lower())
        self.assertEqual(rollback["ci_manifest_sha256"], self.digest)
        for side in ("rollback", "candidate"):
            payload = snapshot(self.output / side)
            self.assertEqual({k: train.digest(v) for k, v in payload.items()}, rollback[side])
            self.assertFalse(any("NMX" in k or "IntelXeFB" in k or "GPUBundles" in k for k in payload))
        self.assertEqual(snapshot(self.output / "rollback"), snapshot(self.oc))
        pkg = self.output / "candidate/Kexts/IntelXe.kext/Contents/MacOS/IntelXe"
        self.assertTrue(pkg.stat().st_mode & 0o111)
        self.assertEqual(pkg.read_bytes(), b"candidate")
        candidate = plistlib.loads((self.output / "candidate/config.plist").read_bytes())
        self.assertEqual(candidate, train.overlay(config(), "psr1"))
        self.assertEqual(snapshot(self.usb), self.start)
        self.assertEqual(snapshot(self.ci), original)

    def test_identity_change_and_copy_tamper_never_publish(self):
        def switch(cmd):
            if Path(cmd[0]).name == "kmutil":
                self.part["DiskUUID"] = self.mount_id = KERNEL
        self.hook = switch
        self.assertEqual(self.stage(), 1)
        self.assertIn("identity changed", self.log)
        self.assertFalse(self.output.exists())
        self.hook = None
        self.part["DiskUUID"] = self.mount_id = UUID
        def change(cmd):
            if Path(cmd[0]).name == "kmutil":
                (self.ci / "kexts/IntelXe.kext/Contents/MacOS/IntelXe").write_bytes(b"tampered")
        self.hook = change
        self.assertEqual(self.stage(), 1)
        self.assertIn("payload changed", self.log)
        self.assertFalse(self.output.exists())
        self.assertFalse(list(self.base.glob(".usb-train-*")))
        self.assertEqual(snapshot(self.usb), self.start)

    def test_failed_manifest_sync_never_exposes_partial_rollback(self):
        with patch.object(train.os, "fsync", side_effect=OSError("interrupted")):
            self.assertEqual(self.stage(), 1)
        self.assertFalse(self.output.exists())
        self.assertEqual(snapshot(self.usb), self.start)
        self.assertFalse(list(self.base.glob(".usb-train-*")))

    def test_replaced_output_parent_never_receives_the_payload(self):
        parent = self.base / "private"
        parent.mkdir()
        self.output = parent / "plan"

        def swap(_fd):
            parent.rename(self.base / "former")
            parent.mkdir()

        with patch.object(train.os, "fsync", side_effect=swap):
            self.assertEqual(self.stage(), 1)
        self.assertIn("stage parent changed", self.log)
        self.assertEqual(list(parent.iterdir()), [])
        self.assertEqual(list((self.base / "former").iterdir()), [])
        self.assertEqual(snapshot(self.usb), self.start)

    def test_bad_plist_or_validator_edit_does_not_reach_staging(self):
        write(self.oc / "config.plist", b"<?xml version='1.0'?><plist><broken>")
        self.assertEqual(self.stage(), 1)
        self.assertNotIn("kmutil", self.tools())
        write(self.oc / "config.plist", self.source)

        def change(cmd):
            if Path(cmd[0]).name == "ocvalidate":
                write(Path(cmd[-1]), self.source)
        self.hook = change
        self.assertEqual(self.stage(), 1)
        self.assertIn("candidate changed", self.log)
        self.assertNotIn("kmutil", self.tools())
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
