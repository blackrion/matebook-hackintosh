"""Compatibility facade aggregating plugin_run, bootstrap, and ci_bundle."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil  # Re-exported for callers/tests patching dev_runner.shutil.
import subprocess  # Re-exported for callers/tests patching dev_runner.subprocess.
import sys

if __package__:
    from . import bootstrap as _bootstrap
    from . import ci_bundle as _ci_bundle
    from . import plugin_run as _plugin_run
else:
    _tools_dir = str(Path(__file__).resolve().parents[1])
    if _tools_dir not in sys.path:
        sys.path.insert(0, _tools_dir)
    from hacktion_lib import bootstrap as _bootstrap
    from hacktion_lib import ci_bundle as _ci_bundle
    from hacktion_lib import plugin_run as _plugin_run

# Re-export bootstrap symbols.
SYSTEM_BUNDLE = _bootstrap.SYSTEM_BUNDLE
DEFAULT_PREBUILT_DIR = _bootstrap.DEFAULT_PREBUILT_DIR
_infer_github_repo = _bootstrap._infer_github_repo
_ensure_symlink = _bootstrap._ensure_symlink
_unlink_top_symlinks = _bootstrap._unlink_top_symlinks
_extract_archive_into = _bootstrap._extract_archive_into
_try_github_download = _bootstrap._try_github_download
_bootstrap_local_item = _bootstrap._bootstrap_local_item
cmd_bootstrap = _bootstrap.cmd_bootstrap
add_bootstrap_subparser = _bootstrap.add_bootstrap_subparser

# Re-export ci_bundle symbols.
DEFAULT_CI_BUNDLE_ROOT = _ci_bundle.DEFAULT_CI_BUNDLE_ROOT
_sha256_file = _ci_bundle._sha256_file
_verify_sha256_manifest = _ci_bundle._verify_sha256_manifest
_copy_tree_preserve = _ci_bundle._copy_tree_preserve
_stage_ci_artifacts = _ci_bundle._stage_ci_artifacts
_resolve_ci_run_id = _ci_bundle._resolve_ci_run_id
cmd_pull_ci = _ci_bundle.cmd_pull_ci
add_pull_ci_subparser = _ci_bundle.add_pull_ci_subparser

# Re-export plugin_run symbols.
INTERPOSE_SRC = _plugin_run.INTERPOSE_SRC
BUILD_INTELXE_SH = _plugin_run.BUILD_INTELXE_SH
DEFAULT_PLUGIN_OUT = _plugin_run.DEFAULT_PLUGIN_OUT
DEFAULT_INTERPOSE_DIR = _plugin_run.DEFAULT_INTERPOSE_DIR
_detect_sdk = _plugin_run._detect_sdk
_detect_mesa_include = _plugin_run._detect_mesa_include
ensure_interpose_dylib = _plugin_run.ensure_interpose_dylib
_resolve_or_build_plugin = _plugin_run._resolve_or_build_plugin


def cmd_run(args: argparse.Namespace) -> int:
    """Delegate to plugin_run.cmd_run while honoring patches on dev_runner.ensure_interpose_dylib."""
    return _plugin_run.cmd_run(args, ensure_interpose=ensure_interpose_dylib)


def add_run_subparser(subparsers: argparse._SubParsersAction) -> argparse.ArgumentParser:
    # The workspace launcher registers native before the extension commands.
    native = subparsers.choices.get("native")
    if native is not None:
        native.add_argument("--gate", action="store_true", help="Check CDB, AST, changed modules and affected Clang SA")
        native.add_argument("--json", action="store_true", help="Emit --gate results as JSON")
        native.add_argument("--profile", action="store_true", help="Time offline native checks and report cache health")
        native.add_argument("--all-tests", action="store_true", help="Run parallel repository unit tests")
        native.add_argument("--changed", action="store_true", help="Check native modules changed since HEAD")
    return _plugin_run.add_run_subparser(subparsers, handler=cmd_run)


def _build_standalone_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Hacktion zero-reboot dev runner & toolchain bootstrapper")
    sub = p.add_subparsers(dest="cmd", required=True)
    add_run_subparser(sub)
    add_bootstrap_subparser(sub)
    add_pull_ci_subparser(sub)
    return p


__all__ = [
    "BUILD_INTELXE_SH",
    "DEFAULT_CI_BUNDLE_ROOT",
    "DEFAULT_INTERPOSE_DIR",
    "DEFAULT_PLUGIN_OUT",
    "DEFAULT_PREBUILT_DIR",
    "INTERPOSE_SRC",
    "SYSTEM_BUNDLE",
    "_bootstrap_local_item",
    "_build_standalone_parser",
    "_copy_tree_preserve",
    "_detect_mesa_include",
    "_detect_sdk",
    "_ensure_symlink",
    "_extract_archive_into",
    "_infer_github_repo",
    "_resolve_ci_run_id",
    "_resolve_or_build_plugin",
    "_sha256_file",
    "_stage_ci_artifacts",
    "_try_github_download",
    "_unlink_top_symlinks",
    "_verify_sha256_manifest",
    "add_bootstrap_subparser",
    "add_pull_ci_subparser",
    "add_run_subparser",
    "cmd_bootstrap",
    "cmd_pull_ci",
    "cmd_run",
    "ensure_interpose_dylib",
    "shutil",
    "subprocess",
]


if __name__ == "__main__":
    tools_dir = str(Path(__file__).resolve().parents[1])
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    parser = _build_standalone_parser()
    ns = parser.parse_args()
    raise SystemExit(ns.func(ns))
