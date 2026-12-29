#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the checkout-local clang database. Never run staging or live scripts."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT/"native-metal/scripts"))
from mesa_brw import mesa

DB = Path(os.getenv("HACKTION_NATIVE_CDB", ROOT / "compile_commands.json"))
MODULES = ("native-input", "native-platform", "native-kext", "native-metal", "native-media")
CPP = (".cpp", ".cc", ".cxx", ".C")
M1_AIR_TESTS = {"pipeline_relocation.c", "m1_compile.c", "metal_replay.m", "xe_metal_live_probe.m", "xe_m1_live_probe.c"}
CACHE = Path(tempfile.gettempdir()) / ("hacktion-cdb-" + hashlib.sha256(str(ROOT).encode()).hexdigest()[:16])


def output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def source_files(root, suffixes):
    """Prune generated trees before descending, including local Mesa builds."""
    with os.scandir(root) as entries:
        for entry in entries:
            if entry.is_dir(follow_symlinks=False):
                if not entry.name.startswith((".", "build")):
                    yield from source_files(entry.path, suffixes)
            elif entry.name.endswith(suffixes) and entry.is_file():
                yield Path(entry.path)


def sources():
    for module in MODULES:
        files = sorted(p.relative_to(ROOT) for p in source_files(ROOT/module, (*CPP, ".c", ".m", ".mm")))
        if not files:
            raise SystemExit(f"no translation units in {module}")
        yield from files


def kernel(p):
    module, folder = p.parts[:2]
    return p.suffix in CPP and (
        (module == "native-input" and folder in ("core", "keyboard", "kext")) or
        (module == "native-platform" and folder == "flmh-trim" and p.name != "sim.cpp") or
        (module == "native-kext" and folder in ("XeGraphics", "XeFramebuffer")))


def system(*dirs):
    return [arg for d in dirs for arg in ("-isystem", str(d))]


def publish(path, data):
    """Keep unchanged inputs stable and never expose a partially written file."""
    if path.is_file() and path.read_bytes() == data:
        return
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        f.write(data)
    os.replace(f.name, path)


def guc_header(common, check):
    relative = Path("intelxe-mtl/firmware/mtl_guc_70.bin")
    if "XE_GUC_CSS" in os.environ:
        firmware = Path(os.environ["XE_GUC_CSS"])
        if not firmware.is_file():
            raise SystemExit(f"missing XE_GUC_CSS: {firmware}")
    else:
        firmware = ROOT/relative if (ROOT/relative).is_file() else common/relative
        if not firmware.is_file():
            return None
    data = firmware.read_bytes()
    manifest = (ROOT/relative.parent/"probe-guc.sha256").read_text()
    expected, = [line.split()[0] for line in manifest.splitlines() if "i915/mtl_guc_70.bin" in line]
    if len(data) != 320320 or hashlib.sha256(data).hexdigest() != expected:
        raise SystemExit("invalid GuC CSS")
    header = CACHE/"mtl_css.inc"
    content = b"\n".join((",".join(map(str, data[i:i+32])) + ",").encode() for i in range(0, len(data), 32))
    if check:
        if not header.is_file() or header.read_bytes() != content:
            raise SystemExit("stale GuC header: run scripts/gen_native_cdb.py")
    else:
        CACHE.mkdir(mode=0o700, parents=True, exist_ok=True)
        publish(header, content)
    return header


def prepare(src, modules):
    """Materialize real generated headers outside read-only module trees."""
    CACHE.mkdir(mode=0o700, parents=True, exist_ok=True)
    if "native-media" in modules:
        publish(CACHE/"mos_utilities.h", b"")
    xml = src/"src/intel/genxml"
    if "native-media" in modules and (xml/"gen_pack_header.py").exists():
        for name, extra in (("gen125_pack.h", []), ("pack.h", ["--include-symbols", "MFX_PIPE_BUF_ADDR_STATE,MEMORYADDRESSATTRIBUTES,HEVC_ARBITRATION_PRIORITY"])):
            data = subprocess.check_output(["python3", "-B", xml/"gen_pack_header.py", "--engines", "video", "--pack", *extra, xml/"gen125.xml"])
            publish(CACHE/name, data)
    if "native-kext" not in modules:
        return
    if subprocess.run(["xcrun", "-sdk", "macosx", "metal", "--version"], capture_output=True).returncode == 0:
        def metallib(name):
            source = ROOT/"native-metal/tests"/(name+".metal")
            with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
                air, lib = Path(tmp)/"shader.air", Path(tmp)/"shader.metallib"
                subprocess.run(["xcrun", "-sdk", "macosx", "metal", "-c", source, "-o", air], check=True)
                subprocess.run(["xcrun", "-sdk", "macosx", "metallib", air, "-o", lib], check=True)
                return subprocess.check_output(["xxd", "-i"], input=lib.read_bytes())

        publish(CACHE/"m1_air.inc",
            b"static const unsigned char m1_vector[]={\n" + metallib("vec_add") +
            b"};\nstatic const unsigned char m1_triangle[]={\n" + metallib("tri_render") + b"};\n")


def flags(p, sdk, resource, src, includes, *, guc=None):
    module, folder = p.parts[:2]
    args = ["-arch", "x86_64", "-Wall", "-Wextra", "-Werror", "-O2"]
    if p.suffix in (*CPP, ".mm"):
        args += ["-std=c++17"]
    if p.suffix in (".m", ".mm"):
        args += ["-fobjc-arc"]
    elif p.suffix == ".c" and p.name != "va_factory.c":
        args += ["-std=c11"]
    if module == "native-platform" and folder == "flmh-trim":
        args += ["-DFLMH_NATIVE_ALLOW_START=1"]
    if kernel(p):
        args += ["-mkernel", "-fapple-kext", "-fno-exceptions", "-fno-rtti", "-DKERNEL", "-nostdinc"]
        args += system(sdk/"System/Library/Frameworks/Kernel.framework/Headers", resource/"include")
        if module != "native-platform":
            args += ["-I" + module + "/abi/25G342"]
        if module == "native-input":
            args += ["-DFLMH_INPUT_ALLOW_START=1", "-DFLMH_KBD_ALLOW_START=1"]
        if module == "native-kext":
            enabled = int(guc is not None)
            args += [f"-DXE_ALLOW_LIVE_HW_START={enabled}"]
            if p.stem == folder:
                args += ["-mno-omit-leaf-frame-pointer", "-DXE_VA_VERIFIED=0"] if enabled else ["-momit-leaf-frame-pointer"]
            if enabled and p.name == "Provider.cpp":
                args += ["-I" + str(guc.parent)]
        return args
    args += ["-isysroot", str(sdk)]
    if module == "native-kext":
        if p.suffix in CPP and p.stem not in ("binding", "scheduler", "surfaces", "dual"):
            args += ["-DXE_ALLOW_LIVE_HW_START=1"]
        if p.stem in ("encode_batches", "XeMTLDevice", "pipeline_relocation", "m1_compile", "xe_m1_live_probe", "xe_batch_decode"):
            args += ["-Inative-metal", *includes]
        if p.name in M1_AIR_TESTS:
            args += ["-I" + str(CACHE), "-UNDEBUG"]
    if module == "native-metal" and folder != "air":
        args += includes
    if module == "native-platform" and folder == "scheduler":
        args += ["-pthread"]
    if module == "native-platform" and p.stem == "display_metal":
        args += ["-Wno-deprecated-declarations"]
    if module == "native-media":
        if p.stem in ("mesa_dw51", "intel_dw51"):
            args = ["-arch", "x86_64", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-std=c11" if p.suffix == ".c" else "-std=c++17", "-isysroot", str(sdk)]
        if folder == "avd_driver":
            args += ["-g", "-Imatebook14-native/tools/native-bringup/gva-abi"]
        if p.stem.startswith("intel_"):
            default = ROOT/".devtools/prebuilt/media-driver-8d86c52"
            base = Path(os.getenv("INTEL_MEDIA_SRC", default))/"media_softlet/agnostic"
            hw = base/"Xe_M_plus/Xe_LPM_plus/hw"
            args += ["-I" + str(CACHE), *system(base/"common/hw", base/"common/shared/classtrace", hw/"vdbox")]
            if p.stem == "intel_c1":
                args += system(base/"Xe_M_plus/Xe_LPM_plus_base/hw")
            if p.stem == "intel_avp_vebox":
                args += system(hw)
        if p.stem in ("reference", "mesa_dw51"):
            dirs = [CACHE, src/"src", src/"src/intel/genxml", src/"include"]
            args += system(*dirs) if p.stem == "reference" else ["-I" + str(d) for d in dirs]
    return args


def missing_dependency(p, args):
    if p.parent.name == "vdbox" and p.stem.startswith("intel_"):
        if not any(d.endswith("/hw/vdbox") and Path(d).is_dir() for d in args):
            return "Intel media-driver (INTEL_MEDIA_SRC)"
    if p.name in ("reference.c", "mesa_dw51.c") and p.parent.name == "vdbox":
        if not (CACHE/("pack.h" if p.stem == "mesa_dw51" else "gen125_pack.h")).exists():
            return "Mesa video genxml"
    if p.name in M1_AIR_TESTS and not (CACHE/"m1_air.inc").is_file():
        return "Metal toolchain (m1_air.inc)"
    if (p.parent.name == "xe_submit" or p.stem in (
            "encode_batches", "XeMTLDevice", "pipeline_relocation", "m1_compile", "xe_m1_live_probe", "xe_batch_decode",
            "air_render", "air_to_intel",
            "dump_3layer", "test_generic", "generic_v3", "generic_v4", "test_fc_corpus", "test_quartzcore_corpus",
            "test_skylight_corpus")) and not any(a.endswith("/src/intel/genxml") for a in args):
        return "Mesa BRW/NIR headers"
    return None


def existing_references(common):
    old = DB if DB.exists() else common/DB.name
    entries = []
    if old.exists():
        for e in json.loads(old.read_text()):
            # Relative native entries are regenerated here even when their
            # directory still points at the primary checkout.
            if Path(e["file"]).parts[0] in MODULES:
                continue
            if old != DB:
                e = json.loads(json.dumps(e).replace(str(common)+"/", str(ROOT)+"/"))
            file = (ROOT/e["directory"]/e["file"]).resolve()
            if file.is_file() and not any(file.is_relative_to(ROOT/m) for m in MODULES):
                entries.append(e)
    return entries


def macos_sdk():
    return Path(output("xcrun", "--show-sdk-path"))


def compile_command(p, sdk, resource=None, src=None, includes=(), *, guc=None):
    cc = "clang++" if p.suffix in (*CPP, ".mm") else "clang"
    return [cc, *flags(p, sdk, resource, src, includes, guc=guc), "-c", str(p)]


def generate(check=False, modules=MODULES, *, references=None):
    common = Path(output("git", "rev-parse", "--path-format=absolute", "--git-common-dir")).parent
    sdk = macos_sdk()
    resource = Path(output("xcrun", "clang", "-print-resource-dir"))
    src, includes = mesa()
    src = Path(os.getenv("MESA_SRC", src))
    guc = guc_header(common, check)
    if not check:
        prepare(src, modules)
    native = [dict(directory=str(ROOT), file=str(p),
                   arguments=compile_command(p, sdk, resource, src, includes, guc=guc)) for p in sources()]

    # Serialize only the read/merge/replace step, across both workspace writers.
    # An explicit refs --write always targets the workspace, even in a CI environment.
    db = DB if references is None else ROOT/"compile_commands.json"
    lock = os.open(ROOT, os.O_RDONLY)
    try:
        fcntl.flock(lock, fcntl.LOCK_SH if check else fcntl.LOCK_EX)
        entries = (existing_references(common) if references is None else references) + native
        data = (json.dumps(entries, indent=2) + "\n").encode()
        if check:
            if not db.is_file() or db.read_bytes() != data:
                raise SystemExit("stale compile_commands.json: run scripts/gen_native_cdb.py")
        else:
            publish(db, data)
    finally:
        os.close(lock)
    print(f"{len(entries)} compile commands ({len(native)} native)")
    return entries


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    generate(parser.parse_args().check)
