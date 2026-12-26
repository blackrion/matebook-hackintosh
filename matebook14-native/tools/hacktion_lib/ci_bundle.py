"""GitHub Actions CI artifact downloader, SHA-256 verifier, and bundler (`hacktion pull-ci`)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if __package__:
    from .bootstrap import _infer_github_repo
    from .paths import ROOT, _guard_output_path, _resolve_caller_path
else:
    _tools_dir = str(Path(__file__).resolve().parents[1])
    if _tools_dir not in sys.path:
        sys.path.insert(0, _tools_dir)
    from hacktion_lib.bootstrap import _infer_github_repo
    from hacktion_lib.paths import ROOT, _guard_output_path, _resolve_caller_path

DEFAULT_CI_BUNDLE_ROOT = ROOT / ".devtools/ci-bundle"


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _verify_sha256_manifest(base_dir: Path, manifest_name: str = "SHA256SUMS.txt") -> int:
    """Verify every entry in a CI artifact's SHA256SUMS.txt without shell forks."""
    manifest = base_dir / manifest_name
    if not manifest.is_file():
        raise FileNotFoundError(f"Missing checksum manifest: {manifest}")
    lines = [ln.strip() for ln in manifest.read_text(encoding="utf-8").splitlines() if ln.strip()]
    if not lines:
        raise ValueError(f"Empty checksum manifest: {manifest}")
    verified = 0
    for line in lines:
        parts = line.split(None, 1)
        if len(parts) != 2:
            raise ValueError(f"Malformed checksum line in {manifest}: {line}")
        want_sha, raw_rel = parts[0].lower(), parts[1].lstrip("*").strip()
        rel_path = Path(raw_rel)
        if rel_path.is_absolute() or ".." in rel_path.parts:
            raise ValueError(f"Unsafe path in {manifest}: {raw_rel}")
        target = base_dir / rel_path
        if target.is_symlink() or not target.is_file():
            raise FileNotFoundError(f"Missing or invalid artifact file: {target}")
        got_sha = _sha256_file(target)
        if got_sha != want_sha:
            raise ValueError(f"SHA-256 mismatch for {raw_rel}: got {got_sha[:12]}, want {want_sha[:12]}")
        verified += 1
    return verified


def _copy_tree_preserve(src: Path, dst: Path) -> None:
    if dst.exists() or dst.is_symlink():
        if dst.is_dir() and not dst.is_symlink():
            shutil.rmtree(dst)
        else:
            dst.unlink()
    dst.parent.mkdir(parents=True, exist_ok=True)
    cp = subprocess.run(["/bin/cp", "-cpR", str(src), str(dst)], capture_output=True)
    if cp.returncode != 0:
        shutil.copytree(src, dst, symlinks=False)


def _stage_air_runtime(bundle: Path, paths: list[Path] | None) -> str:
    contents = bundle / "Contents"
    mac = contents / "MacOS"
    runtime = mac / "air-runtime"
    # Never sign through a link into the original artifact or the host.
    if bundle.is_symlink() or any(p.is_symlink() for p in bundle.rglob("*")):
        raise ValueError(f"Unexpected symlink in staged driver: {bundle}")
    llvm = runtime / "libLLVM.dylib"
    if llvm.is_file() and llvm.stat().st_size:
        return "bundled"
    # Incomplete synthetic/partial bundles lack Info.plist or core binaries and cannot be signed as a bundle.
    if not (
        (contents / "Info.plist").is_file()
        and (mac / "NVMTLDriver").is_file()
        and (mac / "libnvmtl_translate.dylib").is_file()
    ):
        return "missing"

    if paths is None:
        paths = [
            ROOT / ".devtools/prebuilt/air-runtime",
            Path("/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime"),
            ROOT / "intelxe-mtl/build/nullmoth/air-runtime",
        ]
    for source in paths:
        candidate = source / "libLLVM.dylib"
        if not candidate.is_file() or not candidate.stat().st_size or not os.access(candidate, os.R_OK):
            continue
        if runtime.is_dir():
            shutil.rmtree(runtime)
        # Use shutil.copy (not copy2) so macOS SF_RESTRICTED st_flags on backup/system dylibs
        # never trigger non-root os.chflags(Operation not permitted) during pull-ci staging.
        shutil.copytree(source, runtime, symlinks=False, copy_function=shutil.copy)
        for dylib in runtime.glob("*.dylib"):
            dylib.chmod(0o755)
        licenses = source.parent / "air-runtime-licenses"
        if source.parent.name == "MacOS":
            licenses = source.parent.parent / "Resources/air-runtime"
        if licenses.is_dir():
            shutil.copytree(licenses, contents / "Resources/air-runtime", symlinks=False,
                            copy_function=shutil.copy, dirs_exist_ok=True)

        targets = sorted(runtime.glob("*.dylib"))
        targets.append(mac / "libnvmtl_translate.dylib")
        if (mac / "nvmtl-air-dis").exists():
            targets.append(mac / "nvmtl-air-dis")
        targets.extend([mac / "NVMTLDriver", bundle])
        for target in targets:
            subprocess.run(["codesign", "-f", "-s", "-", str(target)], check=True)
        return "hydrated"
    return "missing"


def _stage_ci_artifacts(
    raw_dir: Path, out_dir: Path, air_runtime_paths: list[Path] | None = None,
) -> dict[str, object]:
    """Verify downloaded CI artifacts and assemble a staged bundle directory."""
    kexts_src = raw_dir / "kexts-ci-bundle"
    user_src = raw_dir / "userspace-ci-bundle"
    if not kexts_src.is_dir() and not user_src.is_dir():
        raise FileNotFoundError(f"Neither kexts-ci-bundle nor userspace-ci-bundle found in {raw_dir}")

    verified_files = 0
    if kexts_src.is_dir():
        verified_files += _verify_sha256_manifest(kexts_src)
    if user_src.is_dir():
        verified_files += _verify_sha256_manifest(user_src)

    out_dir.parent.mkdir(parents=True, exist_ok=True)
    staged = Path(tempfile.mkdtemp(dir=str(out_dir.parent), prefix=f".{out_dir.name}-stage-"))
    kexts_staged: list[str] = []
    userspace_staged: list[str] = []
    air_runtime_status = "missing"
    try:
        if kexts_src.is_dir():
            (staged / "kexts").mkdir(parents=True, exist_ok=True)
            for item in sorted(kexts_src.glob("*.kext")):
                if item.is_dir():
                    _copy_tree_preserve(item, staged / "kexts" / item.name)
                    kexts_staged.append(item.name)

        if user_src.is_dir():
            gpu_dir = staged / "GPUBundles"
            gpu_dir.mkdir(parents=True, exist_ok=True)
            bundle = user_src / "NVMTLDriver.bundle"
            if bundle.is_dir():
                staged_bundle = gpu_dir / bundle.name
                _copy_tree_preserve(bundle, staged_bundle)
                air_runtime_status = _stage_air_runtime(staged_bundle, air_runtime_paths)
                userspace_staged.append("GPUBundles/NVMTLDriver.bundle")
            interpose = user_src / "nvmtl_interpose.dylib"
            if interpose.is_file():
                shutil.copy2(interpose, gpu_dir / "nvmtl_interpose.dylib")
                userspace_staged.append("GPUBundles/nvmtl_interpose.dylib")
            nvmtl_dir = user_src / "nvmtl"
            if nvmtl_dir.is_dir():
                _copy_tree_preserve(nvmtl_dir, gpu_dir / "nvmtl")
                userspace_staged.append("GPUBundles/nvmtl")
            for extra_dir in ("vulkan", "bin"):
                cand = user_src / extra_dir
                if cand.is_dir():
                    _copy_tree_preserve(cand, staged / extra_dir)
                    userspace_staged.append(extra_dir)

        # Write unified SHA256SUMS.txt covering all staged files.
        sum_lines: list[str] = []
        for f in sorted(p for p in staged.rglob("*") if p.is_file() and p.name != "SHA256SUMS.txt"):
            rel = f.relative_to(staged).as_posix()
            sum_lines.append(f"{_sha256_file(f)}  {rel}")
        (staged / "SHA256SUMS.txt").write_text("\n".join(sum_lines) + "\n", encoding="utf-8")

        if out_dir.exists() or out_dir.is_symlink():
            if out_dir.is_dir() and not out_dir.is_symlink():
                shutil.rmtree(out_dir)
            else:
                out_dir.unlink()
        os.replace(staged, out_dir)
    except BaseException:
        shutil.rmtree(staged, ignore_errors=True)
        raise

    return {
        "bundle_dir": str(out_dir),
        "verified_input_files": verified_files,
        "kexts": kexts_staged,
        "userspace": userspace_staged,
        "air_runtime_status": air_runtime_status,
        "manifest": str(out_dir / "SHA256SUMS.txt"),
    }


def _resolve_ci_run_id(gh_bin: str, repo: str, pr: int | None, run_id: str | None) -> str:
    if run_id:
        return str(run_id).strip()
    if pr is not None:
        cp = subprocess.run(
            [gh_bin, "pr", "view", str(pr), "--repo", repo, "--json", "headRefOid"],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"Failed to query PR #{pr}: {(cp.stderr or cp.stdout).strip()}")
        head_sha = json.loads(cp.stdout).get("headRefOid", "")
        if not head_sha:
            raise RuntimeError(f"PR #{pr} returned empty headRefOid")
        cp2 = subprocess.run(
            [
                gh_bin, "run", "list", "--repo", repo, "--workflow", "ci.yml",
                "--commit", head_sha, "--json", "databaseId,status,conclusion", "--limit", "10",
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if cp2.returncode != 0:
            raise RuntimeError(f"Failed to list CI runs for PR #{pr}: {(cp2.stderr or cp2.stdout).strip()}")
        runs = json.loads(cp2.stdout or "[]")
        for r in runs:
            if r.get("conclusion") == "success":
                return str(r["databaseId"])
        if runs:
            return str(runs[0]["databaseId"])
        raise RuntimeError(f"No CI workflow run found for PR #{pr} ({head_sha[:10]})")

    branch_cp = subprocess.run(
        ["git", "--no-optional-locks", "rev-parse", "--abbrev-ref", "HEAD"],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
    )
    branch = branch_cp.stdout.strip() if branch_cp.returncode == 0 else "main"
    for cand_branch in (branch, "main"):
        if not cand_branch or cand_branch == "HEAD":
            continue
        cp3 = subprocess.run(
            [
                gh_bin, "run", "list", "--repo", repo, "--workflow", "ci.yml",
                "--branch", cand_branch, "--status", "success", "--limit", "1", "--json", "databaseId",
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if cp3.returncode == 0:
            runs = json.loads(cp3.stdout or "[]")
            if runs:
                return str(runs[0]["databaseId"])
    raise RuntimeError(f"No successful CI run found for repo {repo}")


def cmd_pull_ci(args: argparse.Namespace) -> int:
    """Download and SHA-256 verify kexts-ci-bundle + userspace-ci-bundle from GitHub Actions."""
    gh_bin = shutil.which("gh") or (
        str(Path.home() / ".local/bin/gh") if (Path.home() / ".local/bin/gh").is_file() else None
    )
    if not gh_bin:
        print("ERROR: gh CLI not found in PATH or ~/.local/bin/gh", file=sys.stderr)
        return 1

    repo = getattr(args, "repo", None) or _infer_github_repo()
    if not repo:
        print("ERROR: cannot infer GitHub repo; pass --repo owner/name", file=sys.stderr)
        return 2

    pr_num = getattr(args, "pr", None)
    run_arg = getattr(args, "run_id", None)
    emit_json = bool(getattr(args, "json", False))

    try:
        run_id = _resolve_ci_run_id(gh_bin, repo, pr_num, run_arg)
        raw_out = getattr(args, "output", None)
        target_out = (
            _resolve_caller_path(raw_out, Path.cwd())
            if raw_out
            else (DEFAULT_CI_BUNDLE_ROOT / f"run-{run_id}").resolve()
        )
        out_dir = _guard_output_path(target_out, "--output directory", forbid_active_repos=True)
    except (ValueError, RuntimeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    out_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=str(out_dir.parent), prefix=".ci-dl-") as dl_tmp:
        dl_dir = Path(dl_tmp)
        cmd = [
            gh_bin, "run", "download", run_id, "--repo", repo, "--dir", str(dl_dir),
            "-n", "kexts-ci-bundle", "-n", "userspace-ci-bundle",
        ]
        cp = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if cp.returncode != 0:
            print(f"ERROR: gh run download {run_id} failed: {(cp.stderr or cp.stdout).strip()}", file=sys.stderr)
            return cp.returncode or 1
        try:
            summary = _stage_ci_artifacts(dl_dir, out_dir)
        except (OSError, ValueError, subprocess.CalledProcessError) as exc:
            print(f"ERROR: artifact verification/staging failed: {exc}", file=sys.stderr)
            return 1

    summary["repo"] = repo
    summary["run_id"] = run_id
    plugin_path = out_dir / "GPUBundles/NVMTLDriver.bundle"
    if emit_json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"Pulled & verified CI run {run_id} ({repo}) -> {out_dir}")
        print(f"  Verified files: {summary['verified_input_files']}")
        print(f"  Kexts ({len(summary['kexts'])}): {', '.join(summary['kexts']) or 'none'}")
        print(f"  Userspace: {', '.join(summary['userspace']) or 'none'}")
        if plugin_path.is_dir():
            if summary["air_runtime_status"] == "missing":
                print("WARNING: missing air-runtime/libLLVM.dylib. Do not overwrite "
                      "/Library/GPUBundles/NVMTLDriver.bundle!", file=sys.stderr)
            else:
                print(f"  Zero-reboot test: ./hacktion run --plugin {plugin_path} -- <cmd>")
    return 0


def add_pull_ci_subparser(subparsers: argparse._SubParsersAction) -> argparse.ArgumentParser:
    p = subparsers.add_parser(
        "pull-ci",
        help="Download & SHA-256 verify cloud-built kexts + userspace CI bundles into .devtools/ci-bundle/",
    )
    target = p.add_mutually_exclusive_group()
    target.add_argument("--pr", type=int, help="Pull artifacts from a PR's latest CI run")
    target.add_argument("--run", dest="run_id", help="Pull artifacts from a specific GitHub Actions run ID")
    p.add_argument("--repo", help="GitHub owner/repo slug (default: inferred from git origin)")
    p.add_argument("--output", help="Custom output directory (default: .devtools/ci-bundle/run-<id>)")
    p.add_argument("--json", action="store_true", help="Emit JSON summary")
    p.set_defaults(func=cmd_pull_ci)
    return p
