"""Build and verify two independent SMCBatteryManager bundles, offline."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
DEPS_LOCK = json.loads((HERE.parent / "dependencies.lock.json").read_text())


def _resolve_lock(deps):
    vsmc = deps["VirtualSMC"]
    bat = deps["SMCBatteryManager"]
    return {
        "version": vsmc["revision"],
        "commit": vsmc["commit"],
        "url": bat["archive_url"],
        "archive_sha256": vsmc["archive_sha256"],
        "tree_sha256": bat["tree_sha256"],
        "patch_sha256": bat["patch_sha256"],
        "providers": {
            name: {"version": deps[name]["revision"], "imports": list(imports)}
            for name, imports in bat["provider_imports"].items()
        },
        "patched_sha256": dict(bat["patched_sha256"]),
    }


LOCK = _resolve_lock(DEPS_LOCK)
PATCH = HERE / "smcbatterymanager-native.patch"
OUT = Path("/tmp/vsmc-battery-out")
NAME = "SMCBatteryManager"
IDENT = "ru.usrsse2." + NAME
VERSION = LOCK["version"]


def run(*cmd, cwd=None):
    return subprocess.check_output(cmd, cwd=cwd, text=True).strip()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def prepare(out):
    require(out.resolve().parent == Path("/tmp").resolve() and not out.is_symlink(),
            "use a private direct child of /tmp")
    out.mkdir(mode=0o700, exist_ok=True)
    require(out.is_dir() and out.stat().st_uid == os.getuid() and not out.stat().st_mode & 0o022,
            "unsafe output directory")
    os.environ.update(TMPDIR=str(out), CLANG_MODULE_CACHE_PATH=str(out / "modules"))


def inputs():
    if "BATTERY_SDK" in os.environ:
        return Path(os.environ["BATTERY_SDK"])
    prebuilt = ROOT / ".devtools/prebuilt"
    for cand in (prebuilt / "battery", prebuilt / "lilu-vsmc-sdk", prebuilt):
        if (cand / "vsmc" / ("VirtualSMC-" + VERSION)).is_dir() or (cand / "vsmc.tar.gz").is_file():
            return cand
    return OUT


def source():
    base = inputs()
    tree = base / "vsmc" / ("VirtualSMC-" + VERSION)
    return tree if tree.is_dir() else base / "vsmc.tar.gz"


def stage(src, dst):
    require(sha(PATCH) == LOCK["patch_sha256"], "patch checksum mismatch")
    if src.is_dir():
        require(src.resolve() not in dst.resolve().parents, "output inside source")
        shutil.copytree(src, dst, symlinks=True)
    else:
        require(sha(src) == LOCK["archive_sha256"], "archive checksum mismatch")
        dst.mkdir()
        run("tar", "-xf", src, "--strip-components=1", "-C", dst)
    digest = hashlib.sha256()
    for p in sorted(dst.rglob("*")):
        require(not p.is_symlink(), "unexpected source symlink")
        if p.is_file():
            digest.update(p.relative_to(dst).as_posix().encode() + b"\0" +
                          hashlib.sha256(p.read_bytes()).digest())
    require(digest.hexdigest() == LOCK["tree_sha256"], "source tree mismatch")
    git = ["git", "-c", "apply.ignoreWhitespace=no", "apply", "--unidiff-zero", "--whitespace=error"]
    run(*git, "--check", PATCH, cwd=dst)
    run(*git, PATCH, cwd=dst)
    sensor = dst / "Sensors" / NAME
    for name, expected in LOCK["patched_sha256"].items():
        require(sha(sensor / name) == expected, "unexpected patch result: " + name)
    return sensor


def verify(bundle, providers):
    info = bundle / "Contents/Info.plist"
    binary = bundle / "Contents/MacOS" / NAME
    run("plutil", "-lint", info)
    run("codesign", "--verify", "--deep", "--strict", bundle)
    require(run("lipo", "-archs", binary) == "x86_64", "unexpected architecture")
    require("KEXTBUNDLE" in run("otool", "-hv", binary), "not a kext")
    require("_kmod_info" in run("nm", "-gjU", binary).split(), "missing kmod_info")
    require(run("otool", "-L", binary).splitlines() == [str(binary) + ":"], "linked dylib")
    imports = set(run("nm", "-uj", binary).split())
    for name, spec in LOCK["providers"].items():
        contents = providers[name] / "Contents"
        meta = plistlib.loads((contents / "Info.plist").read_bytes())
        require(meta["CFBundleVersion"] == spec["version"] and
                meta["CFBundleIdentifier"] == "as.vit9696." + name, name + " version/id mismatch")
        exports = set(run("nm", "-arch", "x86_64", "-gjU", contents / "MacOS" / name).split())
        require(imports & exports == set(spec["imports"]), name + " import mismatch")
    print(run("dwarfdump", "--uuid", binary), sha(binary))
    return sha(binary)


def build(work, src, mk, lilu, providers):
    work.mkdir()
    tree = work / "src"
    sensor = stage(src, tree)
    bundle = work / (NAME + ".kext")
    binary = bundle / "Contents/MacOS" / NAME
    binary.parent.mkdir(parents=True)
    plist = (sensor / "Info.plist").read_text()
    for key, val in dict(DEVELOPMENT_LANGUAGE="en", EXECUTABLE_NAME=NAME,
                         PRODUCT_BUNDLE_IDENTIFIER=IDENT, PRODUCT_NAME=NAME,
                         MODULE_VERSION=VERSION, **{"PRODUCT_NAME:rfc1034identifier": NAME}).items():
        plist = plist.replace("$(" + key + ")", val)
    require("$(" not in plist, "unresolved bundle setting")
    (bundle / "Contents/Info.plist").write_text(plist)

    # Equivalent to Xcode's generated module info. The plugin defines its own entry points.
    module = work / "module.c"
    module.write_text(f"""#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *), _stop(kmod_info_t *, void *);
extern kern_return_t {NAME}_kern_start(kmod_info_t *, void *), {NAME}_kern_stop(kmod_info_t *, void *);
KMOD_EXPLICIT_DECL({IDENT}, "{VERSION}", _start, _stop)
kmod_start_func_t *_realmain = {NAME}_kern_start;
kmod_stop_func_t *_antimain = {NAME}_kern_stop;
int _kext_apple_cc = __APPLE_CC__;
""")
    arch = ["-arch", "x86_64", "-mmacosx-version-min=15.0"]
    common = [*arch, "-mkernel", "-nostdinc", "-I", mk / "Headers", "-DKERNEL"]
    objects = [work / "module.o"]
    run("clang", *common, "-c", module, "-o", objects[0])
    for cpp in sorted(sensor.glob("*.cpp")):
        obj = work / (cpp.stem + ".o")
        run("clang++", *common, "-fapple-kext", "-msse2", "-isystem", lilu / "Contents/Resources",
            "-isystem", tree, "-DKERNEL_PRIVATE", "-DDRIVER_PRIVATE", "-DAPPLE", "-DNeXT",
            "-DPRODUCT_NAME=" + NAME, "-DMODULE_VERSION=" + VERSION, "-std=c++17",
            "-fno-rtti", "-fno-exceptions", "-fno-builtin", "-fno-common", "-O2", "-g0",
            "-Wno-sign-conversion", "-Wno-implicit-int-conversion", "-c", cpp.name, "-o", obj,
            cwd=sensor)
        objects.append(obj)
    run("clang++", *arch, "-fapple-kext", "-nostdlib", "-Xlinker", "-kext",
        "-L", mk / "Library/x86_64", *objects, "-lkmodc++", "-lkmod", "-lcc_kext", "-o", binary)
    run("codesign", "--sign", "-", "--timestamp=none", bundle)
    return bundle, verify(bundle, providers)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-dir", type=Path, help="pristine source directory or .tar.gz")
    parser.add_argument("--out", type=Path, default=OUT)
    parser.add_argument("--kexts-dir", default=os.environ.get("BATTERY_KEXTS"),
                        help="directory containing provider kexts (or set BATTERY_KEXTS)")
    args = parser.parse_args()
    if not args.kexts_dir or not Path(args.kexts_dir).expanduser().is_dir():
        parser.error("provide an existing directory via --kexts-dir or BATTERY_KEXTS")
    kexts = Path(args.kexts_dir).expanduser().resolve()
    out = args.out.absolute()
    prepare(out)
    src = args.src_dir or source()
    mk = Path(os.environ.get("MKSDK", ROOT / "intelxe-mtl/external/MacKernelSDK"))
    lilu = Path(os.environ.get("LILU", inputs() / "lilu/Lilu.kext"))
    providers = {name: kexts / (name + ".kext") for name in LOCK["providers"]}
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        bundle, first = build(work / "first", src, mk.resolve(), lilu.resolve(), providers)
        _, second = build(work / "second", src, mk.resolve(), lilu.resolve(), providers)
        require(first == second, "non-reproducible signed Mach-O")
        dest = out / bundle.name
        if dest.exists():
            require(dest.is_dir() and not dest.is_symlink(), "unsafe destination")
            dest.rename(work / "previous.kext")
        bundle.rename(dest)
        print("Verified", dest, first)


if __name__ == "__main__":
    main()
