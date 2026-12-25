"""Prebuilt toolchain cache & GitHub release bootstrapper (`hacktion bootstrap`)."""
from __future__ import annotations

import argparse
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
    from .paths import INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path
else:
    _tools_dir = str(Path(__file__).resolve().parents[1])
    if _tools_dir not in sys.path:
        sys.path.insert(0, _tools_dir)
    from hacktion_lib.paths import INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path

SYSTEM_BUNDLE = Path("/Library/GPUBundles/NVMTLDriver.bundle")
DEFAULT_PREBUILT_DIR = ROOT / ".devtools/prebuilt"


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
