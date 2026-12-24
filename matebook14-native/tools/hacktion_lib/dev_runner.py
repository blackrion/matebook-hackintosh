"""Zero-reboot user-space Metal plugin runner (`run`) and prebuilt toolchain bootstrapper (`bootstrap`)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

if __package__:
    from .paths import FASTBUILD, INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path
else:
    _tools_dir = str(Path(__file__).resolve().parents[1])
    if _tools_dir not in sys.path:
        sys.path.insert(0, _tools_dir)
    from hacktion_lib.paths import FASTBUILD, INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path

SYSTEM_BUNDLE = Path("/Library/GPUBundles/NVMTLDriver.bundle")
INTERPOSE_SRC = INTELXE_REPO / "user/tests/plugin/nvmtl_interpose.m"
BUILD_INTELXE_SH = INTELXE_REPO / "nullmoth/build/build-intelxe.sh"
DEFAULT_PLUGIN_OUT = ROOT / ".devtools/build-plugin"
DEFAULT_INTERPOSE_DIR = ROOT / ".devtools/bench-bin"
DEFAULT_PREBUILT_DIR = ROOT / ".devtools/prebuilt"
DEFAULT_CI_BUNDLE_ROOT = ROOT / ".devtools/ci-bundle"


def _detect_sdk() -> str:
    env_sdk = os.environ.get("MACOS_SDK")
    if env_sdk and Path(env_sdk).is_dir():
        return env_sdk
    sdk26 = Path("/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk")
    if sdk26.is_dir():
        return str(sdk26)
    cp = subprocess.run(["/usr/bin/xcrun", "--show-sdk-path"], capture_output=True, text=True, check=True)
    return cp.stdout.strip()


def _detect_mesa_include(prebuilt_dir: Path) -> Path | None:
    env_inc = os.environ.get("MESA_INCLUDE")
    if env_inc and (Path(env_inc) / "vulkan/vulkan_core.h").is_file():
        return Path(env_inc).resolve()
    for cand in (
        INTELXE_REPO / "mesa/include",
        INTELXE_REPO / "external/Vulkan-Headers/include",
        prebuilt_dir / "Vulkan-Headers/include",
    ):
        if (cand / "vulkan/vulkan_core.h").is_file():
            return cand.resolve()
    return None


def ensure_interpose_dylib(cache_dir: Path | None = None) -> Path:
    """Compile and content-cache nvmtl_interpose.dylib with ad-hoc signing."""
    target_dir = (cache_dir or DEFAULT_INTERPOSE_DIR).resolve()
    _guard_output_path(target_dir, "interpose cache directory", forbid_active_repos=True)
    target_dir.mkdir(parents=True, exist_ok=True)
    if not INTERPOSE_SRC.is_file():
        raise FileNotFoundError(f"Missing interpose source: {INTERPOSE_SRC}")

    sdk = _detect_sdk()
    src_bytes = INTERPOSE_SRC.read_bytes()
    sig_input = f"{sdk}\n".encode("utf-8") + src_bytes
    digest = hashlib.sha256(sig_input).hexdigest()

    dylib_path = target_dir / "nvmtl_interpose.dylib"
    stamp_path = target_dir / "nvmtl_interpose.dylib.sha256"
    if dylib_path.is_file() and stamp_path.is_file() and stamp_path.read_text(encoding="utf-8").strip() == digest:
        return dylib_path

    fd, tmp_name = tempfile.mkstemp(dir=str(target_dir), prefix=".nvmtl_interpose.", suffix=".dylib")
    os.close(fd)
    tmp_path = Path(tmp_name)
    try:
        cmd = [
            "/usr/bin/xcrun",
            "--sdk",
            sdk,
            "clang",
            "-isysroot",
            sdk,
            "-arch",
            "x86_64",
            "-mmacosx-version-min=15.0",
            "-dynamiclib",
            "-fobjc-arc",
            "-O2",
            "-Wall",
            "-Werror",
            "-framework",
            "Foundation",
            "-framework",
            "Metal",
            "-framework",
            "IOKit",
            "-o",
            str(tmp_path),
            str(INTERPOSE_SRC),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run(["codesign", "-f", "-s", "-", str(tmp_path)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.replace(tmp_path, dylib_path)
        stamp_path.write_text(digest + "\n", encoding="utf-8")
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return dylib_path


def _resolve_or_build_plugin(
    plugin_arg: str,
    build_dir: Path,
    prebuilt_dir: Path,
    *,
    opt: str | None = None,
    rebuild: bool = False,
) -> Path:
    if plugin_arg != "auto":
        bundle = _resolve_caller_path(plugin_arg, Path.cwd())
        if not (bundle / "Contents/MacOS/NVMTLDriver").is_file():
            raise FileNotFoundError(f"Invalid NVMTLDriver bundle (missing Contents/MacOS/NVMTLDriver): {bundle}")
        return bundle

    bundle = build_dir / "NVMTLDriver.bundle"
    if not rebuild and (bundle / "Contents/MacOS/NVMTLDriver").is_file():
        return bundle

    _guard_output_path(build_dir, "plugin build directory", forbid_active_repos=True)
    env = dict(os.environ)
    env["OUT"] = str(build_dir)
    env["FASTBUILD_OUT"] = str(build_dir)
    env["NVMTL_SYMLINK_RUNTIME"] = "1"
    env.setdefault("PREBUILT", str(prebuilt_dir))
    if opt:
        env["NVMTL_OPT"] = opt
    mesa_inc = _detect_mesa_include(prebuilt_dir)
    if mesa_inc is not None:
        env["MESA_INCLUDE"] = str(mesa_inc)

    cmd = [
        str(FASTBUILD),
        "--output",
        str(build_dir),
        "bash",
        str(BUILD_INTELXE_SH),
        "plugin-only",
    ]
    cp = subprocess.run(cmd, cwd=str(ROOT), env=env)
    if cp.returncode != 0:
        raise RuntimeError(f"plugin-only build failed with exit code {cp.returncode}")
    if not (bundle / "Contents/MacOS/NVMTLDriver").is_file():
        raise FileNotFoundError(f"plugin-only build did not produce {bundle}")
    return bundle


def cmd_run(args: argparse.Namespace) -> int:
    """Run a target command against a staged NVMTLDriver.bundle via DYLD interpose (0 sudo, 0 kmutil, 0 reboot)."""
    command = list(getattr(args, "command", None) or [])
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        print("ERROR: specify a target command after `hacktion run [options] -- <cmd> [args...]`.", file=sys.stderr)
        return 2

    plugin_arg = getattr(args, "plugin", "auto") or "auto"
    raw_build_dir = getattr(args, "build_dir", None)
    build_dir = _resolve_caller_path(raw_build_dir, Path.cwd()) if raw_build_dir else DEFAULT_PLUGIN_OUT.resolve()
    raw_interpose_dir = getattr(args, "interpose_dir", None)
    interpose_dir = _resolve_caller_path(raw_interpose_dir, Path.cwd()) if raw_interpose_dir else DEFAULT_INTERPOSE_DIR.resolve()
    raw_prebuilt_dir = getattr(args, "prebuilt_dir", None)
    prebuilt_dir = _resolve_caller_path(raw_prebuilt_dir, Path.cwd()) if raw_prebuilt_dir else DEFAULT_PREBUILT_DIR.resolve()
    opt = getattr(args, "opt", None)
    rebuild = bool(getattr(args, "rebuild", False))
    dry_run = bool(getattr(args, "dry_run", False))

    try:
        bundle = _resolve_or_build_plugin(plugin_arg, build_dir, prebuilt_dir, opt=opt, rebuild=rebuild)
        interpose = ensure_interpose_dylib(interpose_dir)
    except (ValueError, FileNotFoundError, RuntimeError, subprocess.CalledProcessError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    env = dict(os.environ)
    env["NVMTL_BUNDLE"] = str(bundle.resolve())
    env["NVMTL_ENABLE"] = "1"
    existing_dyld = env.get("DYLD_INSERT_LIBRARIES", "").strip()
    interpose_str = str(interpose.resolve())
    if existing_dyld:
        parts = [p for p in existing_dyld.split(":") if p and p != interpose_str]
        env["DYLD_INSERT_LIBRARIES"] = ":".join([interpose_str, *parts])
    else:
        env["DYLD_INSERT_LIBRARIES"] = interpose_str

    if dry_run:
        info = {
            "NVMTL_BUNDLE": env["NVMTL_BUNDLE"],
            "NVMTL_ENABLE": env["NVMTL_ENABLE"],
            "DYLD_INSERT_LIBRARIES": env["DYLD_INSERT_LIBRARIES"],
            "command": command,
        }
        print(json.dumps(info, indent=2))
        return 0

    return subprocess.run(command, env=env).returncode


def _infer_github_repo() -> str | None:
    env_repo = os.environ.get("HACKTION_GITHUB_REPO")
    if env_repo:
        return env_repo.strip()
    cp = subprocess.run(
        ["git", "--no-optional-locks", "remote", "get-url", "origin"],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
    )
    if cp.returncode != 0:
        return None
    url = cp.stdout.strip()
    if not url:
        return None
    if url.startswith("git@github.com:"):
        slug = url[len("git@github.com:") :]
    elif "github.com/" in url:
        slug = url.split("github.com/", 1)[1]
    else:
        return None
    if slug.endswith(".git"):
        slug = slug[:-4]
    return slug.strip("/") or None


def _ensure_symlink(link_path: Path, target: Path) -> None:
    if link_path.is_symlink():
        try:
            if link_path.resolve() == target.resolve():
                return
        except OSError:
            pass
        link_path.unlink()
    elif link_path.exists():
        return
    link_path.symlink_to(target.resolve())


def _unlink_top_symlinks(archive_members: list[str], dest_dir: Path) -> None:
    top_names: set[str] = set()
    for raw in archive_members:
        norm = raw.lstrip("./")
        if not norm:
            continue
        parts = Path(norm).parts
        if not parts or ".." in parts or Path(raw).is_absolute():
            raise ValueError(f"Unsafe archive member path refused: {raw}")
        top_names.add(parts[0])
    for top in top_names:
        cand = dest_dir / top
        if cand.is_symlink():
            cand.unlink()


def _extract_archive_into(archive: Path, dest_dir: Path) -> None:
    name = archive.name.lower()
    if name.endswith((".tar.gz", ".tgz", ".tar.xz", ".tar.zst", ".tar")):
        if not name.endswith(".tar.zst"):
            with tarfile.open(archive, "r:*") as tf:
                _unlink_top_symlinks(tf.getnames(), dest_dir)
        subprocess.run(["tar", "-xf", str(archive), "-C", str(dest_dir)], check=True)
    elif name.endswith(".zip"):
        with zipfile.ZipFile(archive, "r") as zf:
            _unlink_top_symlinks(zf.namelist(), dest_dir)
        subprocess.run(["unzip", "-qo", str(archive), "-d", str(dest_dir)], check=True)


def _try_github_download(prebuilt_dir: Path, tag: str, repo: str | None) -> tuple[str, str]:
    """Attempt downloading toolchain-cache release assets via gh CLI or curl."""
    with tempfile.TemporaryDirectory(dir=str(prebuilt_dir), prefix=".gh-dl-") as tmp_str:
        tmp_dir = Path(tmp_str)
        downloaded = False
        method = "none"

        install_items: list[Path] = []
        gh_bin = shutil.which("gh")
        if gh_bin:
            cmd = [gh_bin, "release", "download", tag, "--dir", str(tmp_dir), "--clobber"]
            if repo:
                cmd += ["--repo", repo]
            cp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            if cp.returncode == 0:
                downloaded = True
                method = "gh"
                install_items = sorted(tmp_dir.iterdir())
            else:
                for p in tmp_dir.iterdir():
                    if p.is_dir() and not p.is_symlink():
                        shutil.rmtree(p)
                    else:
                        p.unlink(missing_ok=True)

        if not downloaded and repo:
            curl_bin = shutil.which("curl")
            if curl_bin:
                sdk_bundled = False
                for asset in (
                    "libnvmtl_translate.dylib",
                    "sdk-bundle.tar.gz",
                    "MacKernelSDK.tar.gz",
                ):
                    if asset == "MacKernelSDK.tar.gz" and sdk_bundled:
                        continue
                    url = f"https://github.com/{repo}/releases/download/{tag}/{asset}"
                    dst = tmp_dir / asset
                    cp = subprocess.run(
                        [curl_bin, "-fsSL", "--remove-on-error", "--connect-timeout", "8", "--max-time", "45", "-o", str(dst), url],
                        capture_output=True,
                        text=True,
                    )
                    if cp.returncode == 0 and dst.is_file() and dst.stat().st_size > 0:
                        downloaded = True
                        method = "curl"
                        install_items.append(dst)
                        if asset == "sdk-bundle.tar.gz":
                            sdk_bundled = True
                    else:
                        dst.unlink(missing_ok=True)

        if not downloaded:
            return "unavailable_fallback_local", f"no remote release '{tag}' downloaded"

        for item in install_items:
            if item.name.endswith((".tar.gz", ".tgz", ".tar.xz", ".zip")):
                _extract_archive_into(item, prebuilt_dir)
            elif item.is_file():
                dst = prebuilt_dir / item.name
                if dst.is_symlink():
                    dst.unlink()
                elif dst.is_dir():
                    shutil.rmtree(dst)
                fd, staged_name = tempfile.mkstemp(dir=str(prebuilt_dir), prefix=f".{item.name}.")
                os.close(fd)
                staged = Path(staged_name)
                try:
                    shutil.copy2(item, staged)
                    os.replace(staged, dst)
                except BaseException:
                    staged.unlink(missing_ok=True)
                    raise
        return "downloaded", f"fetched release '{tag}' via {method}"


def _bootstrap_local_item(
    prebuilt_dir: Path,
    name: str,
    candidates: list[Path],
    validator,
) -> dict[str, object]:
    dest = prebuilt_dir / name
    if validator(dest):
        source = "prebuilt"
        if dest.is_symlink():
            source = f"symlink:{dest.resolve()}"
        return {"ready": True, "path": str(dest), "source": source}

    for cand in candidates:
        if validator(cand):
            _ensure_symlink(dest, cand)
            if validator(dest):
                return {"ready": True, "path": str(dest), "source": f"local:{cand.resolve()}"}
    return {"ready": False, "path": str(dest), "source": "missing"}


def cmd_bootstrap(args: argparse.Namespace) -> int:
    """Prepare .devtools/prebuilt/ from GitHub release cache (optional) or read-only local sources."""
    raw_prebuilt = getattr(args, "prebuilt_dir", None)
    prebuilt_dir = _resolve_caller_path(raw_prebuilt, Path.cwd()) if raw_prebuilt else DEFAULT_PREBUILT_DIR.resolve()
    try:
        _guard_output_path(prebuilt_dir, "prebuilt directory", forbid_active_repos=True)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    prebuilt_dir.mkdir(parents=True, exist_ok=True)

    from_github = bool(getattr(args, "from_github", False))
    tag = getattr(args, "tag", "toolchain-cache") or "toolchain-cache"
    repo = getattr(args, "repo", None) or _infer_github_repo()
    emit_json = bool(getattr(args, "json", False))

    github_info: dict[str, str] = {"requested": str(from_github).lower(), "status": "skipped", "detail": ""}
    if from_github:
        try:
            st, detail = _try_github_download(prebuilt_dir, tag, repo)
            github_info = {"requested": "true", "status": st, "detail": detail, "tag": tag, "repo": repo or ""}
        except (subprocess.SubprocessError, OSError) as exc:
            github_info = {
                "requested": "true",
                "status": "unavailable_fallback_local",
                "detail": str(exc),
                "tag": tag,
                "repo": repo or "",
            }

    env_ksdk = Path(os.environ["MACKERNELSDK"]).expanduser() if os.environ.get("MACKERNELSDK") else None
    ksdk_candidates = [p for p in (env_ksdk, INTELXE_REPO / "external/MacKernelSDK") if p is not None]

    items = {
        "MacKernelSDK": _bootstrap_local_item(
            prebuilt_dir,
            "MacKernelSDK",
            ksdk_candidates,
            lambda p: (p / "Headers").is_dir() and (p / "Library/x86_64/libkmod.a").is_file(),
        ),
        "libnvmtl_translate.dylib": _bootstrap_local_item(
            prebuilt_dir,
            "libnvmtl_translate.dylib",
            [
                SYSTEM_BUNDLE / "Contents/MacOS/libnvmtl_translate.dylib",
                INTELXE_REPO / "build/nullmoth/libnvmtl_translate.dylib",
            ],
            lambda p: p.is_file() and p.stat().st_size > 0,
        ),
        "nvmtl-air-dis": _bootstrap_local_item(
            prebuilt_dir,
            "nvmtl-air-dis",
            [
                SYSTEM_BUNDLE / "Contents/MacOS/nvmtl-air-dis",
                INTELXE_REPO / "build/nullmoth/nvmtl-air-dis",
            ],
            lambda p: p.is_file() and p.stat().st_size > 0,
        ),
        "air-runtime": _bootstrap_local_item(
            prebuilt_dir,
            "air-runtime",
            [
                SYSTEM_BUNDLE / "Contents/MacOS/air-runtime",
                INTELXE_REPO / "build/nullmoth/air-runtime",
            ],
            lambda p: (p / "libLLVM.dylib").is_file(),
        ),
        "air-runtime-licenses": _bootstrap_local_item(
            prebuilt_dir,
            "air-runtime-licenses",
            [
                SYSTEM_BUNDLE / "Contents/Resources/air-runtime",
                INTELXE_REPO / "build/nullmoth/air-runtime-licenses",
            ],
            lambda p: p.is_dir(),
        ),
        "Vulkan-Headers": _bootstrap_local_item(
            prebuilt_dir,
            "Vulkan-Headers",
            [INTELXE_REPO / "external/Vulkan-Headers"],
            lambda p: (p / "include/vulkan/vulkan_core.h").is_file(),
        ),
    }

    required_keys = ("MacKernelSDK", "libnvmtl_translate.dylib", "air-runtime")
    ready = all(bool(items[k]["ready"]) for k in required_keys)
    report = {
        "ready": ready,
        "prebuilt_dir": str(prebuilt_dir),
        "github": github_info,
        "items": items,
    }

    if emit_json:
        print(json.dumps(report, indent=2))
    else:
        print(f"Prebuilt directory: {prebuilt_dir}")
        if from_github:
            print(f"GitHub cache ({tag}): {github_info['status']} ({github_info['detail']})")
        for name, meta in items.items():
            mark = "READY" if meta["ready"] else "MISSING"
            print(f"  [{mark:7s}] {name:26s} <- {meta['source']}")
        print(f"Status: {'READY' if ready else 'INCOMPLETE'}")
    return 0 if ready else 1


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


def _stage_ci_artifacts(raw_dir: Path, out_dir: Path) -> dict[str, object]:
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
                _copy_tree_preserve(bundle, gpu_dir / "NVMTLDriver.bundle")
                userspace_staged.append("GPUBundles/NVMTLDriver.bundle")
            interpose = user_src / "nvmtl_interpose.dylib"
            if interpose.is_file():
                shutil.copy2(interpose, gpu_dir / "nvmtl_interpose.dylib")
                userspace_staged.append("GPUBundles/nvmtl_interpose.dylib")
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
        except (OSError, ValueError) as exc:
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


def add_run_subparser(subparsers: argparse._SubParsersAction) -> argparse.ArgumentParser:
    p = subparsers.add_parser(
        "run",
        help="Run a command with staged NVMTLDriver.bundle via DYLD interpose (0 sudo, 0 kmutil, 0 reboot)",
    )
    p.add_argument(
        "--plugin",
        default="auto",
        help="Path to NVMTLDriver.bundle or 'auto' (builds plugin-only into .devtools/build-plugin if absent)",
    )
    p.add_argument("--opt", help="Override NVMTL_OPT when auto-building plugin-only (e.g. -O0, -O1)")
    p.add_argument("--rebuild", action="store_true", help="Force plugin-only rebuild when --plugin auto")
    p.add_argument("--build-dir", help="Override plugin-only build directory (default: .devtools/build-plugin)")
    p.add_argument("--interpose-dir", help="Override nvmtl_interpose.dylib cache dir (default: .devtools/bench-bin)")
    p.add_argument("--prebuilt-dir", help="Override prebuilt cache dir (default: .devtools/prebuilt)")
    p.add_argument("--dry-run", action="store_true", help="Print resolved DYLD/NVMTL env and exit without running")
    p.add_argument("command", nargs=argparse.REMAINDER, help="Target command to run (prefix with --)")
    p.set_defaults(func=cmd_run)
    return p


def add_bootstrap_subparser(subparsers: argparse._SubParsersAction) -> argparse.ArgumentParser:
    p = subparsers.add_parser(
        "bootstrap",
        help="Prepare .devtools/prebuilt/ (MacKernelSDK, libnvmtl_translate.dylib, air-runtime) from GitHub or local",
    )
    p.add_argument("--from-github", action="store_true", help="Try downloading toolchain-cache release before local fallback")
    p.add_argument("--tag", default="toolchain-cache", help="GitHub release tag (default: toolchain-cache)")
    p.add_argument("--repo", help="GitHub owner/repo slug (default: inferred from git origin)")
    p.add_argument("--prebuilt-dir", help="Override prebuilt output directory (default: .devtools/prebuilt)")
    p.add_argument("--json", action="store_true", help="Emit JSON readiness report")
    p.set_defaults(func=cmd_bootstrap)
    return p


def _build_standalone_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Hacktion zero-reboot dev runner & toolchain bootstrapper")
    sub = p.add_subparsers(dest="cmd", required=True)
    add_run_subparser(sub)
    add_bootstrap_subparser(sub)
    add_pull_ci_subparser(sub)
    return p


if __name__ == "__main__":
    # Allow running directly as a standalone module/script.
    tools_dir = str(Path(__file__).resolve().parents[1])
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    parser = _build_standalone_parser()
    ns = parser.parse_args()
    raise SystemExit(ns.func(ns))
