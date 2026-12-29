#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fast (<0.3s) anti-drift, anti-fake-test, and anti-phantom-defense gate.

Runs standalone in `./hacktion native --gate` / Git hooks, and as a `Stop`
lifecycle hook for both Antigravity (`.agents/hooks.json`) and Codex
(`~/.codex/hooks.json`).
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

sys.dont_write_bytecode = True

THIS_REPO = Path(__file__).resolve().parents[1]
MODULES = ("native-input", "native-platform", "native-kext", "native-metal", "native-media")
README_LIMITS = {
    "native-kext": 120,
    "native-metal": 120,
    "native-media": 120,
    "native-input": 160,
    "native-platform": 360,
}
C_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".C", ".h", ".hh", ".hpp", ".hxx", ".inc", ".m", ".mm")
CODE_SUFFIXES = (*C_SUFFIXES, ".py", ".sh")

C_COMMENT_RE = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
    re.DOTALL,
)
LEGACY_PATCH_RE = re.compile(
    r"""(?x)
    \bclass_addProtocol\s*\(
    |\b(?:drm_xe_\w+|DRM_IOCTL_XE_\w+|DRM_XE_\w+)\b
    |\bxe_drm\.h\b
    |IntelXe/uapi
    |IOServiceMatching\s*\(\s*"IntelXe"\s*\)
    |\b(?:XE_PROTOTYPE_TESTS|XePrototypeDevice|XeABIMTL\w*|NM_TEST_TAG|XE_REFLECT_TAG)\b
    |\bimage_audit\.h\b
    """
)
RESERVED_MEMCMP_RE = re.compile(
    r"\bmemcmp\s*\([^;]*\b(?:reserved\w*|padding\w*|pad_?\d+\w*)\b"
)
RESERVED_CMP_RE = re.compile(
    r"""(?x)
    (?:->|\.)\s*(?:reserved\w*|padding\w*|pad_?\d+\w*)\s*(?:\[[^\]]+\])?\s*(?:!=|==)\s*0\b
    |!\s*[A-Za-z_]\w*(?:->|\.)(?:reserved\w*|padding\w*|pad_?\d+\w*)\b
    """
)
FAKE_TOOL_STUB_RE = re.compile(
    r"""(?x)
    for\s+\w+\s+in\s*\([^)]*(?:["']otool["']|["']codesign["'])[\s\S]{0,220}(?:write_text|chmod)
    |case\s+"\$\{0\#\#\*/\}"\s+in[\s\S]{0,240}\b(?:otool|codesign|nm|kmutil)\b
    """
)
RANDOM_RENAME_RE = re.compile(r"\$\{?RANDOM\b")
TRUST_CEREMONY_RE = re.compile(r"\bgpu_bundle_is_path_trusted\b")
LOCAL_INCLUDE_RE = re.compile(r'^\s*#\s*(?:include|import)\s*"[^"]+"', re.MULTILINE)
ARTIFACT_LOAD_RE = re.compile(r"\b(?:dlopen|bundleWithPath|NSBundle)\b")


def walk_files(root, suffixes):
    if not root.is_dir():
        return
    with os.scandir(root) as it:
        for entry in it:
            if entry.is_dir(follow_symlinks=False):
                if not entry.name.startswith((".", "build", "__pycache__")):
                    yield from walk_files(Path(entry.path), suffixes)
            elif entry.is_file(follow_symlinks=False) and entry.name.endswith(suffixes):
                yield Path(entry.path)


def strip_comments(text, suffix):
    if suffix in C_SUFFIXES:
        def repl(match):
            s = match.group(0)
            if s.startswith(("//", "/*")):
                return "\n" * s.count("\n")
            return s
        return C_COMMENT_RE.sub(repl, text)
    lines = []
    for line in text.splitlines():
        stripped = line.lstrip()
        lines.append("" if stripped.startswith("#") else line)
    return "\n".join(lines)


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def is_kernel_source(rel):
    parts = rel.parts
    if len(parts) < 2:
        return False
    mod, folder = parts[0], parts[1]
    return (
        (mod == "native-kext" and folder in ("XeGraphics", "XeFramebuffer"))
        or (mod == "native-input" and folder in ("core", "keyboard", "kext"))
        or (mod == "native-platform" and folder == "flmh-trim" and rel.name != "sim.cpp")
    )


def is_test_path(rel):
    parts = rel.parts
    name = rel.name
    return (
        "tests" in parts
        or name.startswith("test_")
        or name.endswith(("_test.c", "_test.cpp", "_test.py", "_reference.c"))
    )


def check_repo(root):
    root = Path(root).resolve()
    findings = []

    def add(rel, line, rule, message):
        findings.append(dict(file=str(rel), line=line, rule=rule, message=message))

    # 1. README line budgets (block session-log bloat).
    for mod, limit in README_LIMITS.items():
        readme = root / mod / "README.md"
        if readme.is_file():
            count = len(readme.read_text(errors="replace").splitlines())
            if count > limit:
                add(readme.relative_to(root), limit + 1, "readme-bloat",
                    f"{mod}/README.md is {count} lines (limit {limit}); keep architecture truth only")

    # Gather native-* and shared glue/test files once.
    code_cache = {}
    raw_cache = {}
    scan_paths = []
    for mod in MODULES:
        scan_paths.extend(sorted(walk_files(root / mod, CODE_SUFFIXES)))
    for extra in (
        root / "scripts/gen_native_cdb.py",
        root / "matebook14-native/tools/hacktion_lib/native.py",
    ):
        if extra.is_file():
            scan_paths.append(extra)
    test_extras = list(walk_files(root / "matebook14-native/tests", (".py", ".sh")))
    for p in sorted(walk_files(root / "scripts", (".py",))):
        if p.name.startswith("test_") and p.name != "test_native_toolchain.py":
            test_extras.append(p)

    for path in scan_paths + test_extras:
        raw = path.read_text(errors="replace")
        raw_cache[path] = raw
        code_cache[path] = strip_comments(raw, path.suffix)

    # 2. Legacy detours, ObjC runtime protocol patching, phantom reserved-field checks, and fake tests.
    for path in scan_paths:
        rel = path.relative_to(root)
        code = code_cache[path]
        is_symbol_blacklist = rel.as_posix() == "native-kext/scripts/check_metal.sh"
        if not is_symbol_blacklist:
            for m in LEGACY_PATCH_RE.finditer(code):
                add(rel, line_of(code, m.start()), "legacy-or-runtime-patch",
                    f"forbidden non-native detour or runtime patch `{m.group(0).strip()}`")

        if path.suffix in C_SUFFIXES:
            for m in RESERVED_MEMCMP_RE.finditer(code):
                add(rel, line_of(code, m.start()), "phantom-reserved-defense",
                    "memcmp on opaque/reserved ABI field is forbidden")
            if not is_test_path(rel) and not is_kernel_source(rel):
                for m in RESERVED_CMP_RE.finditer(code):
                    add(rel, line_of(code, m.start()), "phantom-reserved-defense",
                        f"over-defensive zero-check on opaque/reserved field `{m.group(0).strip()}`")

        if path.suffix == ".sh" and rel.parts[0] in MODULES:
            for m in RANDOM_RENAME_RE.finditer(code):
                add(rel, line_of(code, m.start()), "fake-test",
                    "random symbol renaming ($RANDOM) in native scripts is forbidden")

        if is_test_path(rel) and rel.parts[0] in MODULES:
            for m in TRUST_CEREMONY_RE.finditer(code):
                add(rel, line_of(code, m.start()), "fake-test",
                    "ceremonial gpu_bundle_is_path_trusted check on temporary build output is forbidden")
            if path.suffix in (".c", ".m") and (
                path.name.startswith("test_") or path.name.endswith("_reference.c")
            ):
                raw = raw_cache[path]
                if not LOCAL_INCLUDE_RE.search(raw) and not ARTIFACT_LOAD_RE.search(code):
                    add(rel, 1, "fake-test",
                        "test neither includes a project header nor loads a built artifact (framework-only fake test)")

    for path in scan_paths + test_extras:
        rel = path.relative_to(root)
        if is_test_path(rel) or "scripts" in rel.parts:
            code = code_cache[path]
            for m in FAKE_TOOL_STUB_RE.finditer(code):
                add(rel, line_of(code, m.start()), "fake-test",
                    "spoofing system Mach-O/kernel CLI tools (otool/codesign/nm/kmutil/ioreg) in tests is forbidden")

    # 3. Orphan .inc / .metal files in native-kext, native-metal, native-media.
    haystack_by_file = dict(raw_cache)
    for folder in ("scripts", "matebook14-native/tools"):
        for p in walk_files(root / folder, CODE_SUFFIXES):
            if p not in haystack_by_file:
                haystack_by_file[p] = p.read_text(errors="replace")

    for mod in ("native-kext", "native-metal", "native-media"):
        for candidate in sorted(walk_files(root / mod, (".inc", ".metal"))):
            name = candidate.name
            stem_re = re.compile(r"\b" + re.escape(candidate.stem) + r"\b") if candidate.suffix == ".metal" else None
            referenced = False
            for other, content in haystack_by_file.items():
                if other == candidate:
                    continue
                if name in content or (stem_re and stem_re.search(content)):
                    referenced = True
                    break
            if not referenced:
                add(candidate.relative_to(root), 1, "orphan-native-file",
                    f"unreferenced {candidate.suffix} file left behind in {mod}")

    findings.sort(key=lambda f: (f["file"], f["line"], f["rule"]))
    return findings


def resolve_hacktion_checkout(candidates):
    expected_common = (THIS_REPO / ".git").resolve()
    for raw in candidates:
        if not raw:
            continue
        p = Path(raw).expanduser()
        if not p.exists():
            continue
        if p.is_file():
            p = p.parent
        p = p.resolve()
        if p == THIS_REPO or THIS_REPO in p.parents:
            return THIS_REPO
        try:
            out = subprocess.check_output(
                ["git", "-C", str(p), "rev-parse", "--show-toplevel", "--path-format=absolute", "--git-common-dir"],
                stderr=subprocess.DEVNULL, text=True, timeout=2,
            ).splitlines()
            if len(out) >= 2 and Path(out[1]).resolve() == expected_common:
                return Path(out[0]).resolve()
        except (OSError, subprocess.SubprocessError):
            continue
    return None


def format_reason(findings):
    head = [f"{f['file']}:{f['line']} [{f['rule']}] {f['message']}" for f in findings[:12]]
    if len(findings) > 12:
        head.append(f"... and {len(findings) - 12} more violation(s)")
    return (
        "Anti-drift / anti-fake-test gate failed. Delete or fix these violations before finishing:\n"
        + "\n".join(head)
    )


def run_hook():
    raw = sys.stdin.read().strip()
    payload = json.loads(raw) if raw else {}

    # Antigravity hooks.json contract (camelCase).
    if "hookEventName" in payload:
        event = payload.get("hookEventName")
        if (
            event != "Stop"
            or payload.get("terminationReason", "NO_TOOL_CALL") != "NO_TOOL_CALL"
            or not payload.get("fullyIdle", True)
            or payload.get("continuationActive", False)
        ):
            print(json.dumps({"decision": "allow"}))
            return 0
        candidates = [payload.get("cwd"), *(payload.get("workspacePaths") or [])]
        checkout = resolve_hacktion_checkout(candidates)
        if checkout is None:
            print(json.dumps({"decision": "allow"}))
            return 0
        findings = check_repo(checkout)
        if findings:
            print(json.dumps({"decision": "continue", "reason": format_reason(findings)}))
        else:
            print(json.dumps({"decision": "allow"}))
        return 0

    # Codex / Claude hooks.json contract (snake_case, strict additionalProperties: false).
    event = payload.get("hook_event_name")
    if event not in ("Stop", "SubagentStop") or payload.get("stop_hook_active", False):
        print("{}")
        return 0
    candidates = [payload.get("cwd"), *(payload.get("workspace_roots") or [])]
    checkout = resolve_hacktion_checkout(candidates)
    if checkout is None:
        print("{}")
        return 0
    findings = check_repo(checkout)
    if findings:
        print(json.dumps({"decision": "block", "reason": format_reason(findings)}))
    else:
        print("{}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", type=Path, default=THIS_REPO)
    parser.add_argument("--hook", action="store_true", help="run as Antigravity/Codex Stop hook")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if args.hook:
        return run_hook()
    start = time.perf_counter()
    findings = check_repo(args.root)
    ms = round((time.perf_counter() - start) * 1000, 1)
    status = "FAIL" if findings else "PASS"
    if args.json:
        print(json.dumps(dict(status=status, elapsed_ms=ms, violations=len(findings), findings=findings)))
    else:
        for f in findings:
            print("{file}:{line} [{rule}] {message}".format(**f))
        print(f"{status} anti-drift gate: {len(findings)} violations ({ms} ms)")
    return int(bool(findings))


if __name__ == "__main__":
    sys.exit(main())
