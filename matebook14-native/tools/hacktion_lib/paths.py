"""Workspace layout and caller-relative output boundaries."""
from __future__ import annotations

import os
from pathlib import Path

from output_guard import guard_output

ROOT = Path(__file__).resolve().parents[3]
INTELXE_REPO = ROOT / "intelxe-mtl"
NATIVE_REPO = ROOT / "matebook14-native"
FASTBUILD = ROOT / "fastbuild"
TOOLS = NATIVE_REPO / "tools"


def _resolve_caller_path(val: str, caller_cwd: Path) -> Path:
    p = Path(val).expanduser()
    return (p if p.is_absolute() else (caller_cwd / p)).resolve()


def _guard_output_path(
    target: Path,
    label: str,
    *,
    forbid_active_repos: bool = False,
    input_path: Path | None = None,
) -> Path:
    extra = (INTELXE_REPO, NATIVE_REPO) if forbid_active_repos else ()
    resolved = guard_output(target, ROOT, label, extra)

    if input_path is not None:
        in_res = input_path.expanduser().resolve()
        same = (
            resolved == in_res
            or resolved.as_posix().lower() == in_res.as_posix().lower()
        )
        if not same and resolved.exists() and in_res.exists():
            try:
                same = os.path.samefile(resolved, in_res)
            except OSError:
                same = False
        if same:
            raise ValueError(f"refusing {label} that overwrites input file: {resolved}")

    return resolved
