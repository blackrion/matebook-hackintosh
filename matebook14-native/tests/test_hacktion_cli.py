"""Offline characterization of the extensionless workspace entry point."""
import contextlib
import io
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / "matebook14-native"
with patch.object(sys, "path", sys.path.copy()):
    cli = runpy.run_path(str(ROOT / "hacktion"))

EXTENSIONS = {
    "field": "tools/hacktion_lib/field.py",
    "scorecard": "tools/hacktion_lib/scorecard.py",
    "cts": "tools/perf-suite/system_cts_probe.py",
    "coexist": "tools/perf-suite/mixed_criticality_bench.py",
    "baseline": "tools/perf-suite/baseline.py",
    "experiment": "tools/perf-suite/experiment.py",
    "trace": "tools/perf-suite/frame_timeline.py",
    "refs": "tools/references.py",
    "edid": "board/flmh-2024/display/edid_color_audit.py",
}


class HacktionCLI(unittest.TestCase):
    def invoke(self, *args):
        self.stdout, self.stderr = io.StringIO(), io.StringIO()
        with patch.object(sys, "argv", ["hacktion", *args]), \
             contextlib.redirect_stdout(self.stdout), contextlib.redirect_stderr(self.stderr):
            try:
                return cli["main"]()
            except SystemExit as exc:
                return exc.code

    def test_help_and_dispatch(self):
        self.assertEqual(self.invoke("--help"), 0)
        self.assertIn("Hacktion Whole-System Native Mac Parity Orchestrator", self.stdout.getvalue())
        for cmd in ("drift", "status", "gate", "check", "bench", "build", "test", "run", "bootstrap", *EXTENSIONS):
            self.assertIn(cmd, self.stdout.getvalue())
        parser = cli["build_parser"]()
        for cmd, field, default in (("status", "json", False), ("check", "scope", "all"),
                                    ("gate", "mode", "diagnose"), ("bench", "target", "all"),
                                    ("build", "only", "IntelXeFB")):
            args = parser.parse_args([cmd])
            self.assertIs(args.func, cli["cmd_" + cmd])
            self.assertEqual(getattr(args, field), default)
        for args in ((), ("unknown",), ("gate", "--offline", "--live"),
                     ("check", "--scope", "bad"), ("bench", "startup")):
            self.assertEqual(self.invoke(*args), 2)
            self.assertTrue(self.stderr.getvalue())

    def test_passthrough(self):
        tail = ["--help", "--unknown", "a b", "--", "-x"]
        self.assertEqual(set(cli["EXTENSIONS"]), set(EXTENSIONS))
        with patch.object(subprocess, "call", return_value=17) as call:
            for name, script in EXTENSIONS.items():
                self.assertEqual(self.invoke(name, *tail), 17)
                call.assert_called_with([sys.executable, "-B", str(NATIVE / script), *tail])
            self.assertEqual(self.invoke("drift"), 17)
            call.assert_called_with([sys.executable, "-B", NATIVE / "tools/drift.py"])
            self.assertEqual(self.invoke("gate", "--offline"), 17)
            call.assert_called_with([sys.executable, "-B", str(NATIVE / "tools/perf-suite/native_mac_gate.py"),
                                     "--offline"])
            self.assertEqual(self.invoke("gate", "--fast"), 17)
            call.assert_called_with([sys.executable, "-B", str(NATIVE / "tools/perf-suite/native_mac_gate.py"),
                                     "--fast"])

    def test_output_and_gate_json(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(subprocess, "run") as run:
            out = Path(tmp) / "out"
            out.write_text("original")
            alias = out.with_name("alias")
            os.link(out, alias)
            for target in (out, alias, out.with_name("OUT"), ROOT / "intelxe-mtl/out"):
                self.assertEqual(self.invoke("gate", "--evidence", str(out), "--json", str(target)), 2)
            self.assertEqual(self.invoke("build", "--output", str(NATIVE / "out")), 2)
            self.assertEqual(self.invoke("gate", "--live", "--quick"), 2)
            run.assert_not_called()
            run.return_value = subprocess.CompletedProcess([], 0, "[]", "bad data")
            self.assertEqual(self.invoke("gate", "--json", str(out)), 1)
            self.assertEqual(out.read_text(), "original")
            run.return_value = subprocess.CompletedProcess([], 7, '{"pass":false}', "")
            self.assertEqual(self.invoke("gate", "--json", str(out), "--quick"), 7)
            self.assertEqual(out.read_text(), '{"pass":false}\n')
            self.assertEqual(out.read_text(), self.stdout.getvalue())
            self.assertEqual(run.call_args.args[0][-4:], ["--mode", "diagnose", "--quick", "--json"])

    def test_build_and_bench(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(subprocess, "run") as run:
            run.return_value.returncode = 9
            self.assertEqual(self.invoke("build", "--only", "fb", "--output", tmp), 9)
            self.assertEqual(run.call_args.args[0][-2:], ["--only", "IntelXeFB"])
            for key in ("OUT", "FASTBUILD_OUT"):
                self.assertEqual(run.call_args.kwargs["env"][key], str(Path(tmp).resolve()))
            self.assertEqual(self.invoke("build", "--only", "plugin", "--output", tmp), 9)
            self.assertEqual(run.call_args.args[0][-1], "plugin-only")
            self.assertEqual(self.invoke("bench", "qos"), 1)
            self.assertEqual(run.call_args.args[0][-2:], ["tools/perf-suite/scheduler_qos_bench.py", "--json"])
            run.reset_mock()
            run.return_value.returncode = 0
            with patch("hacktion_lib.probes._cached_native_probe",
                       side_effect=lambda src, _cache: (0, Path(f"/tmp/fake-{src.stem}"))):
                self.assertEqual(self.invoke("bench", "display"), 2)
                run.assert_not_called()
                run.return_value.stdout = "{}"
                self.assertEqual(self.invoke("bench", "display", "--gui"), 2)
                self.assertEqual(json.loads(self.stdout.getvalue())["status"], "unverified")
                self.assertEqual(run.call_args.args[0], ["/tmp/fake-native_window_drag", "--json"])
                run.reset_mock()
                self.assertEqual(self.invoke("bench", "memory", "--quick"), 0)
            self.assertEqual(
                [call.args[0] for call in run.call_args_list],
                [
                    ["/tmp/fake-cpu_mem_bw", "--quick", "--dram", "--json"],
                    ["/tmp/fake-gpu_uma_bw", "--quick", "--json"],
                ],
            )

    def test_lan_only_between_two_requested_local_interfaces(self):
        with patch("hacktion_lib.probes._cached_native_probe", return_value=(0, Path("/tmp/lan"))), \
                patch.object(subprocess, "run") as run:
            for opts in ([], ["--interfaces", "en0", "en0"], ["--interfaces", "en0", "lo0"],
                         ["--interfaces", "en0", "en1", "--mbps", "121"]):
                self.assertEqual(self.invoke("bench", "lan", *opts), 2)
            self.assertEqual(self.invoke("bench", "all", "--interfaces", "en0", "en1"), 2)
            run.assert_not_called()
            run.side_effect = [subprocess.CompletedProcess([], 1), subprocess.CompletedProcess([], 0)]
            self.assertEqual(self.invoke("bench", "lan", "--interfaces", "en0", "en1", "--quick"), 1)
            self.assertEqual([call.args[0] for call in run.call_args_list],
                             [["/tmp/lan", "en0", "en1", "60", "2"], ["/tmp/lan", "en1", "en0", "60", "2"]])

    def test_audio_exit_status_requires_complete_clean_measurement(self):
        row = dict(synthetic=False, cycles=861, sample_rate=44100, frames=512, span_s=10, late=0, overloads=0)
        with patch("hacktion_lib.probes._cached_native_probe", return_value=(0, Path("/tmp/audio"))), \
                patch.object(subprocess, "run") as run:
            for change, rc in (({}, 0), (dict(overloads=1), 1), (dict(late=1), 1), (dict(span_s=2), 2)):
                run.return_value = subprocess.CompletedProcess([], 0, json.dumps(dict(row, **change)), "")
                self.assertEqual(self.invoke("bench", "audio"), rc)
                self.assertEqual(self.invoke("bench", "audio", "--seconds", "120"), 2)

    def test_cpu_mem_bw_l3_metadata_and_dram_flag(self):
        with tempfile.TemporaryDirectory(prefix="matebook14-native-memtest-", dir="/tmp") as tmp:
            cache = Path(tmp)
            src = NATIVE / "tools/perf-suite/cpu_mem_bw.c"
            rc, exe = cli["_cached_native_probe"](src, cache)
            self.assertEqual(rc, 0)
            cp = subprocess.run([str(exe), "--mb=1", "--iters=1", "--reps=1", "--json"],
                                capture_output=True, text=True, check=True)
            doc = json.loads(cp.stdout)
            for key in ("threads", "MiB_per_array", "read_GBs", "write_GBs", "copy_GBs", "triad_GBs",
                        "l3_MiB", "exceeds_l3"):
                self.assertIn(key, doc)
            self.assertEqual(doc["MiB_per_array"], 1)
            if doc["l3_MiB"] is not None:
                self.assertIs(doc["exceeds_l3"], False)
            bad = subprocess.run([str(exe), "--dram", "--mb=0", "--json"], capture_output=True, text=True)
            self.assertEqual(bad.returncode, 2)

    def test_probe_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, header = root / "tiny.c", root / "optional.h"
            src.write_text('#if 0\n#include "optional.h"\n#endif\nint main(void) {return 0;}\n')
            header.write_text("// first")
            cached = cli["_cached_native_probe"]
            rc, exe = cached(src, root / "cache")
            self.assertEqual(rc, 0)
            self.assertEqual(exe.name, "tiny-" + cli["_probe_digest"](src))
            stamp = exe.stat().st_ino
            self.assertEqual(cached(src, root / "cache"), (0, exe))
            self.assertEqual(exe.stat().st_ino, stamp)
            header.write_text("// changed")
            rc, other = cached(src, root / "cache")
            self.assertEqual(rc, 0)
            self.assertNotEqual(exe, other)
            self.assertTrue(os.access(other, os.X_OK))

    def test_git_scoping(self):
        summary = cli["_git_summary"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "module"
            repo.mkdir()
            with patch.dict(summary.__globals__, ROOT=root, NATIVE_REPO=repo):
                self.assertEqual(summary(repo), {"present": False})
                (root / ".git").mkdir()
                for base, scope in ((root, ["--", "module"]), (repo, [])):
                    if base == repo:
                        (repo / ".git").touch()
                    with patch.dict(summary.__globals__) as env:
                        capture = env["_capture"] = Mock(side_effect=[
                            (0, "main"), (0, "abcdef\0subject"), (0, " M file\n?? new")])
                        self.assertEqual(summary(repo), dict(present=True, branch="main", head="abcdef",
                                                             subject="subject", dirty=True, dirty_count=2))
                        for call in capture.call_args_list:
                            self.assertEqual(call.kwargs["cwd"], base)
                            self.assertEqual(call.args[0][:2], ["git", "--no-optional-locks"])
                        self.assertEqual(capture.call_args.args[0][2:], ["status", "--short", *scope])

    def test_native_check(self):
        with patch.object(subprocess, "run") as run:
            for rc in (0, 5):
                run.return_value = subprocess.CompletedProcess([], rc, "line one\nsummary", "")
                self.assertEqual(self.invoke("check", "--scope", "native"), int(bool(rc)))
                run.assert_called_once_with([sys.executable, "-B", "tools/verify.py"], cwd=str(NATIVE),
                                            capture_output=True, text=True, errors="replace")
                self.assertIn("FAIL:" if rc else "PASS:", (self.stderr if rc else self.stdout).getvalue())
                run.reset_mock()

    def test_xe_check_only_runs_offline_steps(self):
        from hacktion_lib import checks as checks_mod, host_tests as ht_mod
        ran_specs = []

        def fake_host_test(spec, cache_dir):
            ran_specs.append(spec)
            return {"rc": 0, "cache_hit": True, "output": "cached OK"}

        with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", "")) as run, \
             patch.object(checks_mod, "run_host_test_cached", side_effect=fake_host_test):
            self.assertEqual(self.invoke("check", "--scope", "xe"), 0)
            commands = [call.args[0] for call in run.call_args_list]
            self.assertIn(["git", "diff", "--check", "--", "."], commands)
            self.assertIn(["bash", "tools/mtl/test_xe_mtl.sh"], commands)
            self.assertTrue(all(call.kwargs["cwd"] == str(ROOT / "intelxe-mtl")
                                for call in run.call_args_list))
            self.assertEqual({s.source for s in ran_specs}, set(ht_mod.REQUIRED_XE_TESTS))
            for spec in ran_specs:
                self.assertEqual(spec.repo_root, ROOT / "intelxe-mtl")
                self.assertEqual(spec.category, "offline")
                cmd = spec.build_command("/tmp/out")
                self.assertIn("-o", cmd)
                self.assertEqual(cmd[-1], "/tmp/out")

    def test_status_json(self):
        with patch.dict(cli["cmd_status"].__globals__, collect_status=lambda: {"ok": True}):
            self.assertEqual(self.invoke("status", "--json"), 0)
            self.assertEqual(self.stdout.getvalue(), '{\n  "ok": true\n}\n')

    def test_status_redaction(self):
        sanitize = cli["_sanitize_bootargs"]
        self.assertEqual(sanitize("-hctput private=value amfi=0x80 flmhpmepp=256 hcboost=8"),
                         dict(architectural_flags=["-hctput", "hcboost=8"], amfi_relaxed=True))
        for raw, expected in (
            ("amfi=0", False),
            ("amfi=0x4", False),
            ("amfi=0x80", True),
            ("amfi=0x1", True),
            ("amfi=0x2", True),
            ("amfi_get_out_of_my_way=0", False),
            ("amfi_get_out_of_my_way=1", True),
            ("amfi_allow_any_signature=1", True),
            ("amfi_unrestrict_task_for_pid=1", True),
            ("amfi=notanint", True),
        ):
            with self.subTest(raw=raw):
                self.assertEqual(sanitize(raw)["amfi_relaxed"], expected)

    def test_new_dev_loop_commands(self):
        self.assertEqual(self.invoke("test", "--list", "--json"), 0)
        self.assertIn('"total":', self.stdout.getvalue())
        self.assertEqual(self.invoke("run"), 2)
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp) / "NVMTLDriver.bundle"
            (bundle / "Contents/MacOS").mkdir(parents=True)
            (bundle / "Contents/MacOS/NVMTLDriver").write_bytes(b"stub")
            interpose_dir = Path(tmp) / "interpose"
            interpose_dir.mkdir()
            (interpose_dir / "nvmtl_interpose.dylib").write_bytes(b"stub")
            with patch("hacktion_lib.dev_runner.ensure_interpose_dylib",
                       return_value=interpose_dir / "nvmtl_interpose.dylib"):
                self.assertEqual(
                    self.invoke("run", "--plugin", str(bundle), "--dry-run", "--", "/usr/bin/true"),
                    0,
                )
                self.assertIn("DYLD_INSERT_LIBRARIES", self.stdout.getvalue())

    def test_bootstrap_replaces_symlink_without_overwriting_target(self):
        from hacktion_lib import dev_runner
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target_file = root / "system_lib.dylib"
            target_file.write_bytes(b"SYSTEM_ORIGINAL")
            prebuilt = root / "prebuilt"
            prebuilt.mkdir()
            link = prebuilt / "libnvmtl_translate.dylib"
            link.symlink_to(target_file)

            def fake_run(cmd, *a, **kw):
                # Simulate gh release download writing a fresh asset into --dir.
                if "--dir" in cmd:
                    dl_dir = Path(cmd[cmd.index("--dir") + 1])
                    (dl_dir / "libnvmtl_translate.dylib").write_bytes(b"DOWNLOADED_NEW")
                    return subprocess.CompletedProcess(cmd, 0, "", "")
                return subprocess.CompletedProcess(cmd, 0, "", "")

            with patch.object(dev_runner.shutil, "which", return_value="/usr/bin/gh"), \
                 patch.object(dev_runner.subprocess, "run", side_effect=fake_run):
                st, _ = dev_runner._try_github_download(prebuilt, "toolchain-cache", "blackrion/matebook-hackintosh")
            self.assertEqual(st, "downloaded")
            self.assertFalse(link.is_symlink())
            self.assertEqual(link.read_bytes(), b"DOWNLOADED_NEW")
            self.assertEqual(target_file.read_bytes(), b"SYSTEM_ORIGINAL")

            # Partial failed curl output must be discarded when a sibling asset succeeds.
            prebuilt2 = root / "prebuilt2"
            prebuilt2.mkdir()
            (prebuilt2 / "libnvmtl_translate.dylib").write_bytes(b"VALID_CACHED")

            def fake_curl_run(cmd, *a, **kw):
                if "-o" in cmd:
                    dst = Path(cmd[cmd.index("-o") + 1])
                    if dst.name == "libnvmtl_translate.dylib":
                        dst.write_bytes(b"TRUNCATED_PARTIAL")
                        return subprocess.CompletedProcess(cmd, 22, "", "HTTP 500")
                    if dst.name == "MacKernelSDK.tar.gz":
                        # Create a valid minimal tar.gz
                        import tarfile as tf_mod
                        with tf_mod.open(dst, "w:gz") as tf:
                            hdr = root / "dummy_sdk.txt"
                            hdr.write_bytes(b"ok")
                            tf.add(hdr, arcname="MacKernelSDK/dummy.txt")
                        return subprocess.CompletedProcess(cmd, 0, "", "")
                    return subprocess.CompletedProcess(cmd, 22, "", "404")
                return subprocess.run(cmd, *a, **kw)

            real_run = dev_runner.subprocess.run
            with patch.object(dev_runner.shutil, "which", side_effect=lambda b: None if b == "gh" else "/usr/bin/curl"), \
                 patch.object(dev_runner.subprocess, "run", side_effect=lambda cmd, *a, **kw: fake_curl_run(cmd, *a, **kw) if cmd[0] == "/usr/bin/curl" else real_run(cmd, *a, **kw)):
                st2, _ = dev_runner._try_github_download(prebuilt2, "toolchain-cache", "blackrion/matebook-hackintosh")
            self.assertEqual(st2, "downloaded")
            self.assertEqual((prebuilt2 / "libnvmtl_translate.dylib").read_bytes(), b"VALID_CACHED")
            self.assertTrue((prebuilt2 / "MacKernelSDK/dummy.txt").is_file())

            # Curl fallback must request published sdk-bundle.tar.gz (supplying both MacKernelSDK & Vulkan-Headers).
            prebuilt3 = root / "prebuilt3"
            prebuilt3.mkdir()
            requested_assets: list[str] = []

            def fake_curl_sdk_bundle(cmd, *a, **kw):
                if "-o" in cmd:
                    dst = Path(cmd[cmd.index("-o") + 1])
                    requested_assets.append(dst.name)
                    if dst.name == "libnvmtl_translate.dylib":
                        dst.write_bytes(b"XLATE_OK")
                        return subprocess.CompletedProcess(cmd, 0, "", "")
                    if dst.name == "sdk-bundle.tar.gz":
                        import tarfile as tf_mod
                        with tf_mod.open(dst, "w:gz") as tf:
                            hdr = root / "dummy_vk.h"
                            hdr.write_bytes(b"#pragma once\n")
                            tf.add(hdr, arcname="MacKernelSDK/Headers/kern.h")
                            tf.add(hdr, arcname="Vulkan-Headers/include/vulkan/vulkan_core.h")
                        return subprocess.CompletedProcess(cmd, 0, "", "")
                    return subprocess.CompletedProcess(cmd, 22, "", "404")
                return subprocess.run(cmd, *a, **kw)

            with patch.object(dev_runner.shutil, "which", side_effect=lambda b: None if b == "gh" else "/usr/bin/curl"), \
                 patch.object(dev_runner.subprocess, "run", side_effect=lambda cmd, *a, **kw: fake_curl_sdk_bundle(cmd, *a, **kw) if cmd[0] == "/usr/bin/curl" else real_run(cmd, *a, **kw)):
                st3, _ = dev_runner._try_github_download(prebuilt3, "toolchain-cache", "blackrion/matebook-hackintosh")
            self.assertEqual(st3, "downloaded")
            self.assertIn("sdk-bundle.tar.gz", requested_assets)
            self.assertNotIn("MacKernelSDK.tar.gz", requested_assets)
            self.assertTrue((prebuilt3 / "Vulkan-Headers/include/vulkan/vulkan_core.h").is_file())
            self.assertTrue((prebuilt3 / "MacKernelSDK/Headers/kern.h").is_file())

    def test_pull_ci_verifies_checksums_and_rejects_tamper(self):
        import hashlib
        import json
        from hacktion_lib import dev_runner

        def _make_fake_artifacts(dl_dir: Path, tamper: bool = False) -> None:
            kb = dl_dir / "kexts-ci-bundle"
            (kb / "IntelXe.kext/Contents/MacOS").mkdir(parents=True)
            kbin = kb / "IntelXe.kext/Contents/MacOS/IntelXe"
            kbin.write_bytes(b"FAKE_KEXT_BIN")
            ksha = hashlib.sha256(b"FAKE_KEXT_BIN").hexdigest()
            (kb / "SHA256SUMS.txt").write_text(f"{ksha}  ./IntelXe.kext/Contents/MacOS/IntelXe\n")
            if tamper:
                kbin.write_bytes(b"TAMPERED_KEXT")

            ub = dl_dir / "userspace-ci-bundle"
            (ub / "NVMTLDriver.bundle/Contents/MacOS").mkdir(parents=True)
            ubin = ub / "NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver"
            ubin.write_bytes(b"FAKE_NVMTL")
            ip = ub / "nvmtl_interpose.dylib"
            ip.write_bytes(b"FAKE_IP")
            usha = hashlib.sha256(b"FAKE_NVMTL").hexdigest()
            isha = hashlib.sha256(b"FAKE_IP").hexdigest()
            (ub / "SHA256SUMS.txt").write_text(
                f"{usha}  ./NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver\n"
                f"{isha}  ./nvmtl_interpose.dylib\n"
            )

        with tempfile.TemporaryDirectory() as tmp:
            out_ok = Path(tmp) / "bundle-ok"
            real_run = dev_runner.subprocess.run

            def fake_gh(cmd, *a, **kw):
                if cmd[0] == "/usr/bin/gh" and cmd[1:3] == ["run", "download"]:
                    dl_dir = Path(cmd[cmd.index("--dir") + 1])
                    _make_fake_artifacts(dl_dir, tamper=False)
                    return subprocess.CompletedProcess(cmd, 0, "", "")
                return real_run(cmd, *a, **kw)

            with patch.object(dev_runner.shutil, "which", return_value="/usr/bin/gh"), \
                 patch.object(dev_runner.subprocess, "run", side_effect=fake_gh):
                rc = self.invoke(
                    "pull-ci", "--run", "12345", "--repo", "blackrion/matebook-hackintosh",
                    "--output", str(out_ok), "--json",
                )
            self.assertEqual(rc, 0, self.stderr.getvalue())
            payload = json.loads(self.stdout.getvalue())
            self.assertEqual(payload["run_id"], "12345")
            self.assertEqual(payload["kexts"], ["IntelXe.kext"])
            self.assertTrue((out_ok / "kexts/IntelXe.kext/Contents/MacOS/IntelXe").is_file())
            self.assertTrue((out_ok / "GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver").is_file())
            self.assertTrue((out_ok / "SHA256SUMS.txt").is_file())

            # Tampered artifact must be rejected and leave output directory absent.
            out_bad = Path(tmp) / "bundle-bad"

            def fake_gh_tamper(cmd, *a, **kw):
                if cmd[0] == "/usr/bin/gh" and cmd[1:3] == ["run", "download"]:
                    dl_dir = Path(cmd[cmd.index("--dir") + 1])
                    _make_fake_artifacts(dl_dir, tamper=True)
                    return subprocess.CompletedProcess(cmd, 0, "", "")
                return real_run(cmd, *a, **kw)

            with patch.object(dev_runner.shutil, "which", return_value="/usr/bin/gh"), \
                 patch.object(dev_runner.subprocess, "run", side_effect=fake_gh_tamper):
                rc_bad = self.invoke(
                    "pull-ci", "--run", "12346", "--repo", "blackrion/matebook-hackintosh",
                    "--output", str(out_bad),
                )
            self.assertEqual(rc_bad, 1)
            self.assertFalse(out_bad.exists())

    def test_dev_runner_split_modules_and_standalone_help(self):
        from hacktion_lib import bootstrap, ci_bundle, dev_runner, plugin_run
        for mod, syms in (
            (plugin_run, ("INTERPOSE_SRC", "BUILD_INTELXE_SH", "DEFAULT_PLUGIN_OUT",
                          "DEFAULT_INTERPOSE_DIR", "_detect_sdk", "_detect_mesa_include",
                          "ensure_interpose_dylib", "_resolve_or_build_plugin")),
            (bootstrap, ("SYSTEM_BUNDLE", "DEFAULT_PREBUILT_DIR", "_infer_github_repo",
                         "_ensure_symlink", "_unlink_top_symlinks", "_extract_archive_into",
                         "_try_github_download", "_bootstrap_local_item",
                         "cmd_bootstrap", "add_bootstrap_subparser")),
            (ci_bundle, ("DEFAULT_CI_BUNDLE_ROOT", "_sha256_file", "_verify_sha256_manifest",
                         "_copy_tree_preserve", "_stage_ci_artifacts", "_resolve_ci_run_id",
                         "cmd_pull_ci", "add_pull_ci_subparser")),
        ):
            for sym in syms:
                self.assertIs(getattr(dev_runner, sym), getattr(mod, sym))
        cp = subprocess.run(
            [sys.executable, "-B", str(NATIVE / "tools/hacktion_lib/dev_runner.py"), "--help"],
            capture_output=True, text=True,
        )
        self.assertEqual(cp.returncode, 0, cp.stderr)
        for sub in ("run", "bootstrap", "pull-ci"):
            self.assertIn(sub, cp.stdout)

    def test_edid_subcommand_offline(self):
        import json
        sys.path.insert(0, str(NATIVE / "tests"))
        from test_edid_color_audit import EDO142

        with tempfile.TemporaryDirectory(prefix="matebook14-native-hacktion-edid-", dir="/tmp") as tmp:
            edid_bin = Path(tmp) / "panel.bin"
            edid_bin.write_bytes(EDO142)
            cp = subprocess.run(
                [sys.executable, "-B", str(ROOT / "hacktion"), "edid", "--edid", str(edid_bin)],
                capture_output=True, text=True,
            )
            self.assertEqual(cp.returncode, 0, cp.stderr)
            report = json.loads(cp.stdout)
            self.assertEqual(report["edid"]["displayid"]["pixels"], [2880, 1920])
            self.assertEqual(report["edid"]["range_hz"], [48, 120])


if __name__ == "__main__":
    unittest.main()
