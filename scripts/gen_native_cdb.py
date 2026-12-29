#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the checkout-local clang database. Never run staging or live scripts."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DB = Path(os.getenv("HACKTION_NATIVE_CDB", ROOT / "compile_commands.json"))
MODULES = ("native-input", "native-platform", "native-kext", "native-metal", "native-media")
CPP = (".cpp", ".cc", ".cxx", ".C")
UAPI = "intelxe-mtl/kernel/IntelXe/uapi"
M1_AIR_TESTS = {"pipeline_relocation.c", "metal_replay.m", "xe_metal_live_probe.m"}
CACHE = Path(tempfile.gettempdir()) / ("hacktion-cdb-" + hashlib.sha256(str(ROOT).encode()).hexdigest()[:16])


def output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def sources():
    for module in MODULES:
        files = sorted(p.relative_to(ROOT) for p in (ROOT/module).rglob("*")
                       if p.suffix in (*CPP, ".c", ".m", ".mm") and p.is_file()
                       and not any(d.startswith((".", "build")) for d in p.relative_to(ROOT).parts[:-1]))
        if not files:
            raise SystemExit(f"no translation units in {module}")
        yield from files


def protocol_c(p):
    return p.suffix == ".c" and p.parts[:2] in (
        ("native-media", "vdbox"), ("native-platform", "scheduler"))


def kernel(p):
    module, folder = p.parts[:2]
    return p.suffix in CPP and (
        (module == "native-input" and folder in ("core", "keyboard", "kext")) or
        (module == "native-platform" and folder == "flmh-trim" and p.name != "sim.cpp") or
        (module == "native-kext" and folder in ("XeGraphics", "XeFramebuffer")))


def system(*dirs):
    return [arg for d in dirs for arg in ("-isystem", str(d))]


def mesa():
    # Mirror stage1_common.sh and compiler.sh, including Meson's ABI defines.
    patch = ROOT/"native-metal/patches/mesa-f01e9b0.diff"
    key = "mesa-f01e9b07a91f7e7ab730edfbb383b083f146067b-" + hashlib.sha256(patch.read_bytes()).hexdigest()[:12]
    candidates = [(Path("/tmp/mesa-brw-src"), Path("/tmp/mesa-brw-build"))]
    for base in (Path("/tmp/native-metal-proto")/key, ROOT/"native-kext/build"/key):
        candidates.extend((base/"src", base/k) for k in ("build-release", "build-validate"))
    for src, build in candidates:
        db = build/"compile_commands.json"
        if db.exists() and (src/"include").is_dir() and (build/"src/intel/genxml/gen125_pack.h").exists():
            cmd = next(e["command"] for e in json.loads(db.read_text()) if e["file"].endswith("/nir_builder.c"))
            flags = [a for a in shlex.split(cmd) if a.startswith("-D")]
            flags += system(src/"include")
            for d in "src src/compiler src/compiler/nir src/intel src/intel/compiler src/intel/compiler/gen src/intel/compiler/brw src/intel/genxml".split():
                flags += system(build/d, src/d)
            return src, flags
    return candidates[0][0], []


def prepare(common, src, modules):
    """Materialize real generated headers outside read-only module trees."""
    CACHE.mkdir(mode=0o700, parents=True, exist_ok=True)
    firmware = Path(os.getenv("XE_GUC_CSS", ROOT/"intelxe-mtl/firmware/mtl_guc_70.bin"))
    if not firmware.exists() and "XE_GUC_CSS" not in os.environ:
        firmware = common/"intelxe-mtl/firmware/mtl_guc_70.bin"
    if "native-kext" in modules and firmware.exists():
        data = firmware.read_bytes()
        manifest = (ROOT/"intelxe-mtl/firmware/probe-guc.sha256").read_text()
        expected, = [l.split()[0] for l in manifest.splitlines() if "i915/mtl_guc_70.bin" in l]
        if len(data) != 320320 or hashlib.sha256(data).hexdigest() != expected:
            raise SystemExit("invalid GuC CSS")
        (CACHE/"XeGraphics/hw").mkdir(parents=True, exist_ok=True)
        (CACHE/"build").mkdir(exist_ok=True)
        (CACHE/"build/mtl_css.inc").write_text("\n".join(",".join(map(str, data[i:i+32])) + "," for i in range(0,len(data),32)))
    if "native-media" in modules:
        (CACHE/"mos_utilities.h").touch()
    xml = src/"src/intel/genxml"
    if "native-media" in modules and (xml/"gen_pack_header.py").exists():
        for name, extra in (("gen125_pack.h", []), ("pack.h", ["--include-symbols", "MFX_PIPE_BUF_ADDR_STATE,MEMORYADDRESSATTRIBUTES,HEVC_ARBITRATION_PRIORITY"])):
            data = subprocess.check_output(["python3", "-B", xml/"gen_pack_header.py", "--engines", "video", "--pack", *extra, xml/"gen125.xml"])
            (CACHE/name).write_bytes(data)
    if "native-kext" not in modules:
        return
    if subprocess.run(["xcrun", "-sdk", "macosx", "metal", "--version"], capture_output=True).returncode == 0:
        def metallib(name):
            source = ROOT/"native-metal/tests"/(name+".metal")
            air, lib = CACHE/(name+".air"), CACHE/(name+".metallib")
            subprocess.run(["xcrun", "-sdk", "macosx", "metal", "-c", source, "-o", air], check=True)
            subprocess.run(["xcrun", "-sdk", "macosx", "metallib", air, "-o", lib], check=True)
            return subprocess.check_output(["xxd", "-i"], input=lib.read_bytes())

        (CACHE/"resolve.inc").write_bytes(metallib("msaa4x"))
        # Mirror native-kext/scripts/compiler.sh without staging a bundle or requiring a KDK.
        (CACHE/"m1_air.inc").write_bytes(
            b"static const unsigned char m1_vector[]={\n" + metallib("vec_add") +
            b"};\nstatic const unsigned char m1_triangle[]={\n" + metallib("tri_render") + b"};\n")


def flags(p, sdk, resource, src, includes):
    module, folder = p.parts[:2]
    args = ["-arch", "x86_64", "-Wall", "-Wextra", "-Werror", "-O2"]
    if p.suffix in (*CPP, ".mm"):
        args += ["-std=c++17"]
    if p.suffix in (".m", ".mm"):
        args += ["-fobjc-arc"]
    elif p.suffix == ".c" and p.name not in ("handshake.c", "va_factory.c"):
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
            enabled = int((CACHE/"build/mtl_css.inc").exists() or (ROOT/module/"build/mtl_css.inc").exists())
            args += [f"-DXE_ALLOW_LIVE_HW_START={enabled}"]
            if p.stem == folder:
                args += ["-mno-omit-leaf-frame-pointer", "-DXE_VA_VERIFIED=0"] if enabled else ["-momit-leaf-frame-pointer"]
            if enabled and p.name == "Provider.cpp":
                args += ["-I" + str(CACHE/"XeGraphics/hw")]
        return args
    args += ["-isysroot", str(sdk)]
    if module == "native-kext":
        if p.suffix in CPP and p.stem not in ("binding", "scheduler", "surfaces", "dual"):
            args += ["-DXE_ALLOW_LIVE_HW_START=1"]
        if p.stem in ("XeTransport", "encode_batches", "Quad", "XeMTLDevice", "handshake", "gen4", "pipeline_relocation"):
            args += ["-Inative-metal", *includes]
        if p.name in M1_AIR_TESTS:
            args += ["-I" + str(CACHE), "-UNDEBUG"]
        if p.stem in ("XeTransport", "encode_batches", "Quad"):
            args += system(UAPI)
        if p.stem == "Quad":
            args += ["-DNM_HDR"]
        if p.stem == "XeMTLDevice":
            args += ["-Inative-kext/build", "-I" + str(CACHE)]
    if module == "native-metal" and folder != "air":
        args += [*includes, *system(UAPI)]
    if module == "native-platform" and folder == "scheduler":
        args += ["-pthread"]
    if module == "native-platform" and p.stem == "display_metal":
        args += ["-Wno-deprecated-declarations"]
    if module == "native-media":
        if p.stem in ("mesa_dw51", "intel_dw51"):
            args = ["-arch", "x86_64", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-std=c11" if p.suffix == ".c" else "-std=c++17", "-isysroot", str(sdk)]
        if folder in ("avd_driver", "xe_media"):
            args += ["-I" + UAPI]
        if folder == "avd_driver":
            args += ["-g", "-Imatebook14-native/tools/native-bringup/gva-abi"]
        if p.stem == "c2":
            args += ["-DXE_C2_BIND_ONLY"]
        if p.stem.startswith("intel_"):
            base = Path(os.getenv("INTEL_MEDIA_SRC", CACHE))/"media_softlet/agnostic"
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
    if p.name == "XeMTLDevice.m" and not any((d/"resolve.inc").exists() for d in (CACHE, ROOT/"native-kext/build")):
        return "Metal toolchain (resolve.inc)"
    if (p.parent.name == "xe_submit" or p.stem in (
            "XeTransport", "encode_batches", "Quad", "XeMTLDevice", "gen4", "handshake", "pipeline_relocation",
            "air_render", "air_to_intel",
            "dump_3layer", "generic_live", "generic_v3", "generic_v4", "test_fc_corpus", "test_quartzcore_corpus",
            "test_skylight_corpus", "test_helper_live")) and not any(a.endswith("/src/intel/genxml") for a in args):
        return "Mesa BRW/NIR headers"
    return None


def generate(check=False, fast=False, modules=MODULES):
    common = Path(output("git", "rev-parse", "--path-format=absolute", "--git-common-dir")).parent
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
    sdk = Path(output("xcrun", "--show-sdk-path"))
    resource = Path(output("xcrun", "clang", "-print-resource-dir"))
    src, includes = mesa()
    src = Path(os.getenv("MESA_SRC", src))
    if not check and not fast:
        prepare(common, src, modules)
    for p in sources():
        cc = "clang++" if p.suffix in (*CPP, ".mm") else "clang"
        args = flags(p, sdk, resource, src, includes)
        entries.append(dict(directory=str(ROOT), file=str(p), arguments=[cc, *args, "-c", str(p)]))
    data = json.dumps(entries, indent=2) + "\n"
    if check:
        if not DB.exists() or DB.read_text() != data:
            raise SystemExit("stale compile_commands.json: run scripts/gen_native_cdb.py")
    elif not DB.exists() or DB.read_text() != data:
        with tempfile.NamedTemporaryFile("w", dir=DB.parent, delete=False) as f:
            f.write(data)
        os.replace(f.name, DB)
    print(f"{len(entries)} compile commands ({sum(1 for _ in sources())} native)")
    return entries


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    generate(parser.parse_args().check)
