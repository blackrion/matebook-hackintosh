#!/bin/bash
# SPDX-License-Identifier: MIT
# Inspect the Mach-O without loading it. All failures, including tool errors, are fatal.
set -euo pipefail
export LC_ALL=C
exec python3 - "$@" <<'PY'
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

parser = argparse.ArgumentParser(prog="verify-anv.sh", description="Audit a signed IntelXe ANV ICD")
parser.add_argument("library", type=Path)
parser.add_argument("--expect-git", default=os.getenv("MESA_GIT_SHA1_OVERRIDE"))
parser.add_argument("--expect-ufence", action="store_true")
parser.add_argument("--expect-mtl-brc", action="store_true")
args = parser.parse_args()
lib = args.library.resolve()


def reject(message):
    sys.exit(f"verify-anv: {lib}: {message}")


def inspect(*cmd):
    try:
        return subprocess.check_output([*cmd, lib], text=True, errors="replace")
    except (subprocess.CalledProcessError, OSError) as exc:
        reject(f"{' '.join(cmd)} failed: {exc}")


def safe_path(path):
    return (path.startswith(("/usr/lib/", "/System/Library/Frameworks/", "@loader_path/"))
            and ".." not in path.split("/") and "//" not in path)


if not lib.is_file():
    reject("missing library")
if inspect("file", "-b").strip() != "Mach-O 64-bit dynamically linked shared library x86_64":
    reject("expected a thin x86_64 Mach-O dylib")
inspect("codesign", "--verify", "--strict")

# The install name is an identity, not a dependency. Never skip a dependency
# just because its basename or its path resembles that of the input file.
ids = inspect("otool", "-D").splitlines()[1:]
if len(ids) != 1 or ids[0] not in {
    "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib",
    "@rpath/libvulkan_intel.dylib", "@loader_path/libvulkan_intel.dylib",
}:
    reject(f"unexpected install name: {ids}")
deps = [row.strip().split(" (compatibility version ", 1)[0]
        for row in inspect("otool", "-L").splitlines()[1:]]
if len(deps) < 2 or deps[0] != ids[0]:
    reject("invalid otool dependency list")
for dep in deps[1:]:
    if not safe_path(dep):
        reject(f"non-system dependency: {dep}")
loads = inspect("otool", "-l")
if "cmd LC_ID_DYLIB" not in loads:
    reject("missing LC_ID_DYLIB")
for command in loads.split("Load command "):
    if "cmd LC_RPATH" in command:
        match = re.search(r"^\s*path (.*?) \(offset \d+\)", command, re.M)
        if not match or not (match[1] == "@loader_path" or safe_path(match[1])):
            reject(f"unsafe LC_RPATH: {match[1] if match else 'unreadable'}")

required = {
    "vk_icdGetInstanceProcAddr", "vk_icdGetPhysicalDeviceProcAddr",
    "vk_icdNegotiateLoaderICDInterfaceVersion", "nvmtl_anv_device_recover_v1",
    *("nvmtl_anv_surface_" + suffix + "_v1" for suffix in
      ("attach", "cap", "dirty", "import", "vram_cap", "vram_stage", "wait")),
}
exports = set(re.findall(r"^[0-9a-fA-F]+\s+T\s+_(\w+)$", inspect("nm", "-gU"), re.M))
if required - exports:
    reject("missing exports: " + ", ".join(sorted(required - exports)))

strings = inspect("strings").splitlines()
stamps = {m[1] for line in strings
          if (m := re.fullmatch(r"Mesa 27\.0\.0-devel \(git-([0-9a-f]{10})\)", line))}
expected = {"a3ad934832", "f01e9b07a9"}
if args.expect_git is not None:
    if not re.fullmatch("[0-9a-f]{10,40}", args.expect_git):
        reject("expected a hexadecimal MESA_GIT_SHA1_OVERRIDE")
    expected = {args.expect_git[:10]}  # Mesa bin/git_sha1_gen.py truncates to ten.
if len(stamps) != 1 or not stamps <= expected:
    reject(f"expected Mesa 27.0.0-devel with git stamp in {sorted(expected)}, found {sorted(stamps)}")
if args.expect_ufence and not {"ANV_UFENCE", "ANV_UFENCE_SPIN_US"}.issubset(strings):
    reject("missing ANV_UFENCE controls")
if args.expect_mtl_brc:
    # 0111 has no exported flag. The unstripped release build must carry
    # distinct AV1 HuC update functions for Gfx125 and Gfx200 (previously Gfx200 alone).
    updates = set(re.findall(r"^([0-9a-fA-F]+) t _anv_av1_brc_emit_huc_update$",
                             inspect("nm", "-U"), re.M))
    if len(updates) < 2:
        reject("missing MTL BRC alongside Gfx200 (need unstripped AV1 HuC update symbols)")
print(f"PASS {lib} Mesa 27.0.0-devel (git-{stamps.pop()}) "
      f"deps={len(deps)-1} exports={len(required)} sha256={hashlib.sha256(lib.read_bytes()).hexdigest()}")
PY
