#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare the Intel macOS CLC toolchain and relocate its runtime dependencies."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


# Homebrew/core x86_64 Sonoma bottles. New formulae no longer ship Intel
# bottles. Keep the translator on the same LLVM major.minor as libclang.
# llvm: 451e4146974a9ae86a71ffa70ce4494fd340397d
# spirv-llvm-translator: 5de157ec84f0d0e882dd4035a556f02e4ae32ee1
LLVM = "23.1.0"
BOTTLES = {
    "llvm": ("0b0168dc611a9d77aaa62d094178297f8a861d647cc59c43a5dc3f76bd6eb7b2",
             ["bin/llvm-config", "include/llvm", "include/llvm-c", "include/clang",
              "include/clang-c", "lib/clang/23/include", "lib/libLLVM*.dylib", "lib/libclang-cpp*.dylib"]),
    "spirv-llvm-translator": ("5ac6cc78edc0c0ac7626dacae5e90a12cb2ddf0ae4686d69e4ad0d98f4c38b8e",
                              ["include", "lib/pkgconfig", "lib/*.dylib"]),
    "spirv-tools": ("6aaa2f3af843c0cc540ec797ea023da04105278f680bbec07ed0597b980a54e8",
                    ["include", "lib/pkgconfig", "lib/*.dylib"]),
    "glslang": ("42735380880b59539e319bb51d6c3444520adf310c933f5624cc61a73e36400e",
                ["bin/glslang*", "lib/libglslang*.dylib"]),
    "z3": ("c425f32bab80691b5f38e709fbe2c66de6cec21c393128829eab1b80bd0d98c1", ["lib/*.dylib"]),
    "zstd": ("8b8656acd6f30bcbbb9a033ae840afea299c9f0852f71b7540492b0fe7a36742", ["lib/*.dylib"]),
    "pkgconf": ("39cae29fa7487c6ebdd0763764543b242e76e2a0f1013e3f31dcd5a39fe00390",
                ["bin/pkgconf", "bin/pkg-config", "lib/*.dylib"]),
}


def output(*args):
    return subprocess.check_output(args, text=True).strip()


def relocate(path, lib, search=()):
    """Rewrite a *private copy* only. Recurse into non-system dependencies."""
    dylib = path.suffix == ".dylib"
    deps = output("otool", "-L", path).splitlines()[2 if dylib else 1:]
    changes = ["-id", "@rpath/" + path.name] if dylib else []
    for line in deps:
        dep = line.strip().split(" (compatibility version", 1)[0]
        if dep.startswith(("/usr/lib/", "/System/Library/")):
            continue
        name = Path(dep).name
        dest = lib / name
        if not dest.is_file():
            found = next((d / name for d in (Path(dep).parent, *search) if (d / name).is_file()), None)
            if not found:
                sys.exit(f"{path}: cannot bundle {dep}")
            shutil.copy2(found, dest)
            relocate(dest, lib, search)
        relative = "@loader_path/" + os.path.relpath(dest, path.parent)
        if dep != relative:
            changes.extend(["-change", dep, relative])
    for rpath in re.findall(r"cmd LC_RPATH\s+cmdsize \d+\s+path (.*?) \(offset", output("otool", "-l", path)):
        changes.extend(["-delete_rpath", rpath])
    path.chmod(path.stat().st_mode | 0o200)
    if changes:
        subprocess.run(["install_name_tool", *changes, path], check=True)
    subprocess.run(["codesign", "-f", "-s", "-", path], check=True)


def fetch(prefix):
    prefix.mkdir()
    with tempfile.TemporaryDirectory(dir=prefix) as tmp:
        archive = Path(tmp) / "bottle.tar.gz"
        for name, (digest, members) in BOTTLES.items():
            print(f"Fetching {name} sha256:{digest}", flush=True)
            # GHCR's anonymous public pull (the same sentinel used by Homebrew).
            subprocess.run(["curl", "-fsSL", "--proto", "=https", "--retry", "3",
                            "--connect-timeout", "20", "--max-time", "600",
                            "-H", "Authorization: Bearer QQ==", "-o", archive,
                            f"https://ghcr.io/v2/homebrew/core/{name}/blobs/sha256:{digest}"], check=True)
            with archive.open("rb") as fp:
                sha = hashlib.sha256()
                for block in iter(lambda: fp.read(1024 * 1024), b""):
                    sha.update(block)
            if sha.hexdigest() != digest:
                sys.exit(f"{name}: bottle digest mismatch")
            subprocess.run(["tar", "-xzf", archive, "-C", prefix, "--strip-components", "2",
                            *(f"{name}/*/{member}" for member in members)], check=True)
    for pc in (prefix / "lib/pkgconfig").glob("*.pc"):
        pc.chmod(0o644)
        pc.write_text(re.sub(r"^prefix=.*", "prefix=${pcfiledir}/../..", pc.read_text()))
    for path in [*prefix.glob("lib/*.dylib"), *prefix.glob("bin/*")]:
        if not path.is_symlink():
            relocate(path, prefix / "lib")
    if output(prefix / "bin/llvm-config", "--version") != LLVM:
        sys.exit("unexpected Homebrew LLVM version")


def bundle(build, dest):
    lib = dest / "lib"
    lib.mkdir(parents=True)
    glslang = Path(shutil.which("glslangValidator")).resolve()
    search = [Path(output("llvm-config", "--libdir")), glslang.parent.parent / "lib"]
    for pkg in ("LLVMSPIRVLib", "SPIRV-Tools"):
        search.append(Path(output("pkg-config", "--variable=libdir", pkg)))
    for src, name in [(build / "src/compiler/clc/mesa_clc", "mesa_clc"),
                      (build / "src/compiler/spirv/vtn_bindgen2", "vtn_bindgen2"),
                      (glslang, "glslangValidator")]:
        binary = dest / name
        shutil.copy2(src, binary)
        relocate(binary, lib, search)
    (dest / "llvm-version").write_text(output("llvm-config", "--version") + "\n")


if __name__ == "__main__":
    if sys.argv[1:] == ["--llvm-version"]:
        print(LLVM)
    elif len(sys.argv) == 3 and sys.argv[1] == "fetch":
        fetch(Path(sys.argv[2]).resolve())
    elif len(sys.argv) == 4 and sys.argv[1] == "bundle":
        bundle(Path(sys.argv[2]), Path(sys.argv[3]))
    else:
        sys.exit("usage: anv_tools.py --llvm-version | fetch PREFIX | bundle BUILD DEST")
