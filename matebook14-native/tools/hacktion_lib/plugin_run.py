"""Zero-reboot user-space Metal plugin runner (`hacktion run`)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__:
    from .paths import FASTBUILD, INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path
else:
    _tools_dir = str(Path(__file__).resolve().parents[1])
    if _tools_dir not in sys.path:
        sys.path.insert(0, _tools_dir)
    from hacktion_lib.paths import FASTBUILD, INTELXE_REPO, ROOT, _guard_output_path, _resolve_caller_path

INTERPOSE_SRC = INTELXE_REPO / "user/tests/plugin/nvmtl_interpose.m"
BUILD_INTELXE_SH = INTELXE_REPO / "nullmoth/build/build-intelxe.sh"
DEFAULT_PLUGIN_OUT = ROOT / ".devtools/build-plugin"
DEFAULT_INTERPOSE_DIR = ROOT / ".devtools/bench-bin"
DEFAULT_PREBUILT_DIR = ROOT / ".devtools/prebuilt"


def _detect_sdk() -> str:
    env_sdk = os.environ.get("MACOS_SDK")
    if env_sdk and Path(env_sdk).is_dir():
        return env_sdk
    cp = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"], capture_output=True, text=True, check=True)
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


def cmd_run(args: argparse.Namespace, *, ensure_interpose=None) -> int:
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
    interpose_fn = ensure_interpose or ensure_interpose_dylib

    try:
        bundle = _resolve_or_build_plugin(plugin_arg, build_dir, prebuilt_dir, opt=opt, rebuild=rebuild)
        interpose = interpose_fn(interpose_dir)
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


def add_run_subparser(subparsers: argparse._SubParsersAction, *, handler=None) -> argparse.ArgumentParser:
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
    p.set_defaults(func=handler or cmd_run)
    return p
