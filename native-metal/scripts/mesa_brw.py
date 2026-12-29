# SPDX-License-Identifier: MIT
"""One pinned compiler ABI for native Metal, XeMTLDriver and clangd."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
REV = "f01e9b07a91f7e7ab730edfbb383b083f146067b"
PATCH = ROOT/"native-metal/patches/mesa-f01e9b0.diff"
PACK = "src/intel/genxml/gen125_pack.h"
# ISL dispatch tables reference all hardware variants at this revision.
LIBS = ("intel/compiler/brw/libintel_compiler intel/compiler/gen/libintel_compiler_gen "
        "intel/compiler/libintel_compiler_nir compiler/nir/libnir compiler/libcompiler "
        "intel/common/libintel_common intel/dev/libintel_dev intel/mda/libmda "
        "intel/isl/libisl intel/isl/libisl_tiled_memcpy intel/isl/libisl_tiled_memcpy_sse41").split()
LIBS += [f"intel/isl/libisl_per_hw_ver{v}" for v in (40,50,60,70,75,80,90,110,120,125,200,300,350)]
LIBS += "util/libxmlconfig util/libmesa_util util/blake3/libblake3 c11/impl/libmesa_util_c11".split()
TARGETS = [f"src/{lib}.a" for lib in LIBS]
OPTIONS = """-Dcpp_args=-Wno-c99-designator -Dplatforms= -Dvulkan-drivers= -Dgallium-drivers=
-Dvulkan-layers= -Dtools= -Dintel-elk=false -Dintel-rt=disabled -Dllvm=disabled -Dglx=disabled
-Degl=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dshared-glapi=disabled
-Dperfetto=false -Dbuild-tests=false -Dxmlconfig=disabled -Dexpat=disabled -Dspirv-tools=disabled
-Dzstd=disabled -Dzlib=enabled""".split()


def roots():
    key = f"mesa-{REV}-{hashlib.sha256(PATCH.read_bytes()).hexdigest()[:12]}"
    return ROOT/"native-kext/build"/key, Path("/tmp/native-metal-proto")/key


def locate(validate):
    name = "build-validate" if validate else "build-release"
    for base in roots():
        b = base/name
        if ((base/"src/include").is_dir() and (b/PACK).is_file() and (b/"compile_commands.json").is_file()
                and (b/"meson-info/intro-buildoptions.json").is_file()
                and all((b/t).is_file() and (b/t).stat().st_size for t in TARGETS)):
            return b
    return None


def flags(build):
    source = build.parent/"src"
    opts = {e["name"]: e["value"] for e in json.loads((build/"meson-info/intro-buildoptions.json").read_text())}
    validate = build.name == "build-validate"
    for key, expected in {"llvm":"disabled", "spirv-tools":"disabled", "vulkan-drivers":[], "gallium-drivers":[],
                          "buildtype":"debugoptimized" if validate else "release"}.items():
        if opts.get(key) != expected:
            raise SystemExit(f"Unexpected Mesa option {key}={opts.get(key)} in {build}")
    units = json.loads((build/"compile_commands.json").read_text())
    cmd = next(e["command"] for e in units if e["file"].endswith("/nir_builder.c"))
    args = [arg for arg in shlex.split(cmd) if arg.startswith("-D")]
    if validate and any(arg.partition("=")[0] == "-DNDEBUG" for arg in args):
        raise SystemExit("Mesa validation build must enable assertions")
    args += ["-isystem", str(source/"include")]
    for d in "src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml".split():
        args += ["-isystem", str(build/d), "-isystem", str(source/d)]
    return args


def mesa():
    """Read-only discovery for offline checks. Never invoke Ninja from clangd."""
    build = locate(True) or locate(False)
    if build:
        return build.parent/"src", flags(build)
    return next((r/"src" for r in roots() if (r/"src").is_dir()), Path("/tmp/mesa-brw-src")), []


def run(*cmd, **kwargs):
    subprocess.run(cmd, check=True, stdout=sys.stderr, **kwargs)


def checkout(base):
    repo = Path(os.getenv("MESA_REPO", Path.home()/".cache/hacktion-mesa-anv/mesa.git"))
    if subprocess.run(["git", "-C", repo, "cat-file", "-e", REV+"^{commit}"], stderr=subprocess.DEVNULL).returncode:
        if "MESA_REPO" in os.environ:
            raise SystemExit(f"MESA_REPO does not contain {REV}: {repo}")
        repo = base/"upstream"
        run("git", "init", "-q", repo)
        run("git", "-C", repo, "fetch", "--depth=1", "https://gitlab.freedesktop.org/mesa/mesa.git", REV)
    with tempfile.TemporaryDirectory(dir=base) as tmp:
        archive = Path(tmp)/"source.tar"
        tree = Path(tmp)/"src"
        tree.mkdir()
        run("git", "-C", repo, "archive", "-o", archive, REV)
        run("tar", "-xf", archive, "-C", tree)
        # Do not let Git discover the enclosing worktree and skip the patch.
        run("git", "-C", tree, "apply", "--no-index", PATCH, env=dict(os.environ, GIT_CEILING_DIRECTORIES=tmp))
        tree.rename(base/"src")


def prepare(validate, jobs):
    ready = locate(validate)
    if ready:
        return ready
    base = roots()[0]
    base.mkdir(parents=True, exist_ok=True)
    lock = os.open(base, os.O_RDONLY)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX)
        ready = locate(validate)
        if ready:
            return ready
        build = base/("build-validate" if validate else "build-release")
        if not (base/"src").is_dir():
            checkout(base)
        if not (build/"build.ninja").is_file():
            kind = "debugoptimized" if validate else "release"
            run("meson", "setup", build, base/"src", "--buildtype="+kind, *OPTIONS)
        run("ninja", "-C", build, "-j", str(jobs), PACK, *TARGETS)
        return build
    finally:
        os.close(lock)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rsp", type=Path)
    parser.add_argument("jobs", type=int)
    parser.add_argument("validate", choices=("0", "1"))
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("jobs must be positive")
    tools = ROOT/".devtools/prebuilt/native-compiler/bin"
    if (tools/"meson").is_file():
        os.environ["PATH"] = str(tools) + os.pathsep + os.environ["PATH"]
    build = prepare(args.validate == "1", args.jobs)
    print(f"Mesa BRW: {build}", file=sys.stderr)
    options = flags(build)
    with tempfile.NamedTemporaryFile("w", dir=args.rsp.parent, delete=False) as f:
        print(shlex.join(options), file=f)
    os.replace(f.name, args.rsp)
    for target in TARGETS:
        print(build/target)


if __name__ == "__main__":
    main()
