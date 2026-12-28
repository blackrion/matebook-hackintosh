# SPDX-License-Identifier: MIT
"""Offline native-* checks. Build into a disposable directory, never stage or load drivers."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import os
import plistlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT/"scripts"))
from gen_native_cdb import MODULES, generate, kernel, missing_dependency

KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
PY = [sys.executable, "-B"]


def run(*cmd, cwd=ROOT, quiet=False):
    subprocess.run(cmd, cwd=cwd, check=True, stdout=subprocess.DEVNULL if quiet else None)


def check_sources():
    for mod in MODULES:
        for p in (ROOT/mod).rglob("*"):
            if any(part.startswith((".", "build")) for part in p.relative_to(ROOT).parts[:-1]):
                continue
            if p.suffix == ".py":
                compile(p.read_bytes(), str(p), "exec")
            elif p.suffix == ".sh":
                run("bash", "-n", p)
    run(*PY, "-c", "from scripts.verify_native_all import source, SCRIPTS, HERE\n"
        "for group in SCRIPTS: source(group, HERE.parent)", cwd=ROOT/"native-platform")


def host_tests(out, db, fast, compile_one):
    objects = {}

    def host(p):
        flags = ["-arch", "x86_64", "-Wall", "-Wextra", "-Werror", "-O2", "-std=c++17"]
        if p.parts[0] == "native-kext":
            flags.append("-DXE_ALLOW_LIVE_HW_START=1")
        return compile_one(p, ["clang++", *flags, "-c", str(p)] if kernel(p) else db[p], "host")

    def test(name, files, frameworks=(), params=()):
        paths = list(map(Path, files))
        pending = [p for p in paths if p not in objects]
        with ThreadPoolExecutor(4) as pool:
            objects.update(zip(pending, pool.map(host, pending)))
        exe = out/name
        run("clang++", "-arch", "x86_64", *(objects[p] for p in paths),
            *(a for f in frameworks for a in ("-framework", f)), "-o", exe)
        run(exe, *params, cwd=out, quiet=True)
        print("PASS", name, flush=True)

    test("platform", ["native-platform/flmh-trim/sim.cpp"])
    for name in (["keyboard"] if fast else ["keyboard", "sim", "mt2"]):
        files = [f"native-input/tests/{name}.cpp", "native-input/keyboard/Set1.cpp"]
        if name != "keyboard":
            files.extend(p for p in db if p.parts[:2] == ("native-input", "core"))
        test(name, files, ["CoreFoundation", "IOKit"] if name == "mt2" else [])
    test("binding", ["native-kext/tests/binding.cpp"])
    test("ioaccel", ["native-kext/tests/ioaccel.c", "native-kext/XeMTLDriver/IOAccel.c"], ["IOKit"])
    groups = ["test", "test_dpb dpb", "test_c1 xe_lpm", "test_hcp hevc_hcp",
              "test_encode encode_pak", "test_avp_vebox av1_avp vebox"]
    for group in groups[:1] if fast else groups:
        test(group.split()[0], ["native-media/vdbox/"+n+".c" for n in group.split()])
    if fast:
        host(Path("native-metal/air/metallib.c"))
        print("PASS native-metal AIR compile")
        return
    if subprocess.run(["xcrun", "-sdk", "macosx", "metal", "--version"], capture_output=True).returncode == 0:
        run("xcrun", "-sdk", "macosx", "metal", "-c", "native-metal/tests/vec_add.metal", "-o", out/"vec.air")
        run("xcrun", "-sdk", "macosx", "metallib", out/"vec.air", "-o", out/"vec.metallib")
        test("metallib", ["native-metal/tests/test_metallib.c", "native-metal/air/metallib.c",
                          "native-metal/air/air_bc.c"], params=[out/"vec.metallib"])
    else:
        print("SKIP vec_add metallib fixture (Metal toolchain missing)")
    core = [p for p in db if p.parts[0] == "native-kext" and kernel(p) and p.parent.name in ("core", "hw")]
    for p in db:
        if p.parts[:2] == ("native-kext", "tests") and p.suffix == ".cpp" and p.stem != "binding":
            test(p.stem, [p, *core, "native-kext/XeMTLDriver/IOAccel.c"], ["IOKit"])


def abi(out, db, objects):
    # The upstream input verifier uses a relative build/ path. Isolate it.
    (out/"build").mkdir()
    for name, folder in (("FLMHTouchpad", "kext"), ("FLMHKeyboard", "keyboard")):
        binary = out/(name+".kext")/"Contents/MacOS"/name
        binary.parent.mkdir(parents=True)
        info = plistlib.loads((ROOT/"native-input"/folder/"Info.plist").read_bytes())
        if folder == "keyboard":
            # START=1 personality from verify_input.sh.
            info["IOKitPersonalities"] = {"FLMHSet1Provider": dict(
                CFBundleIdentifier=info["CFBundleIdentifier"], IOClass="FLMHSet1Provider",
                IOProviderClass="IOACPIPlatformDevice", IONameMatch="PNP0303")}
        (binary.parents[1]/"Info.plist").write_bytes(plistlib.dumps(info))
        inputs = [obj for p, obj in objects.items() if p.parts[0] == "native-input" and kernel(p)
                  and (p.parts[1] == "keyboard") == (folder == "keyboard")]
        run("clang", "-arch", "x86_64", "-nostdlib", "-Wl,-kext", *inputs, "-o", binary)
        run(*PY, ROOT/"native-input/abi/25G342/verify.py", KDK/"System/Library", binary, "1", cwd=out)
    platform = ROOT/"native-platform/flmh-trim"
    # stage.py publishes outside the checkout. Only verify the temporary bundle.
    name = "FLMHPlatformNative"
    bundle = out/(name+".kext")
    binary = bundle/"Contents/MacOS"/name
    binary.parent.mkdir(parents=True)
    shutil.copy(platform/"Info.plist", bundle/"Contents")
    for lib, version in (("com.apple.iokit.IOACPIFamily", "1.4"), ("com.apple.kpi.unsupported", "25.6.0")):
        run("/usr/libexec/PlistBuddy", "-c", f"Add :OSBundleLibraries:{lib} string {version}", bundle/"Contents/Info.plist")
    run("clang", "-arch", "x86_64", "-nostdlib", "-Wl,-kext",
        objects[Path("native-platform/flmh-trim/FLMHPlatformNative.cpp")], "-o", binary)
    run("codesign", "--force", "--sign", "-", bundle)
    run(*PY, platform/"verify.py", binary, "1")
    xe = out/"native-kext"
    xe.mkdir(exist_ok=True)
    enabled = "-DXE_ALLOW_LIVE_HW_START=1" in db[Path("native-kext/XeGraphics/XeGraphics.cpp")]
    build = Path("isolated" if enabled else "build")
    (xe/build).mkdir(exist_ok=True)
    for name in ("XeGraphics", "XeFramebuffer"):
        (xe/name).symlink_to(ROOT/"native-kext"/name)
        p = Path("native-kext")/name/(name+".cpp")
        run(*db[p][:-2], "-S", p, "-o", xe/build/(name+".s"))
    for p, obj in objects.items():
        if p.parts[0] == "native-kext" and kernel(p) and p.parent.name in ("core", "hw"):
            shutil.copy(obj, xe/build/(p.stem+".o"))
    run(*PY, ROOT/"native-kext/abi/25G342/verify.py", KDK, build, cwd=xe)


def run_native(args):
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    os.environ["PATH"] += os.pathsep + str(Path.home()/".local/bin")
    if not args.codeql:
        run(*PY, "scripts/run_native_ast_lint.py")
    cache = None if args.codeql else shutil.which("ccache")
    print("native compiler cache:", cache or "disabled", flush=True)
    db = {Path(e["file"]): e["arguments"] for e in generate(fast=args.fast)
          if Path(e["file"]).parts[0] in MODULES}
    with tempfile.TemporaryDirectory(prefix="hacktion-native-") as tmp:
        out = Path(tmp)

        def compile_one(p, command, kind="unit"):
            obj = out/(kind+"-"+"-".join(p.parts)+".o")
            run(*([cache] if cache else []), *command, "-o", obj)
            return obj

        if not args.codeql:
            check_sources()
            host_tests(out, db, args.fast, compile_one)
            if args.fast:
                return
            run(*PY, "-m", "unittest", "discover", "-s", "native-platform")
            run(*PY, "native-platform/acpi/verify_minimal_set.py", quiet=True)
        skipped = Counter()
        units = []
        for p, command in db.items():
            if args.codeql and p.suffix in (".m", ".mm"):
                continue
            reason = missing_dependency(p, command)
            if reason:
                skipped[reason] += 1
            else:
                units.append(p)
        for reason, count in skipped.items():
            print(f"::warning::SKIP {count} units requiring {reason}", flush=True)
        if "-DXE_ALLOW_LIVE_HW_START=0" in db[Path("native-kext/XeGraphics/XeGraphics.cpp")]:
            print("::warning::GuC CSS unavailable, checking disabled Xe startup configuration")
        with ThreadPoolExecutor(4) as pool:
            objects = dict(zip(units, pool.map(lambda p: compile_one(p, db[p]), units)))
        print(f"Compiled {len(objects)} native units", flush=True)
        if args.codeql:
            return
        if KDK.is_dir() and subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip() == "25G342":
            for module in ("native-kext", "native-media", "matebook14-native"):
                (out/module).mkdir()
            for sub in ("scripts", "tests"):
                (out/"native-kext"/sub).symlink_to(ROOT/"native-kext"/sub)
            (out/"native-kext/build").mkdir()
            (out/"native-media/abi").symlink_to(ROOT/"native-media/abi")
            (out/"matebook14-native/tools").symlink_to(ROOT/"matebook14-native/tools")
            run(*PY, "tests/va_contract.py", cwd=out/"native-kext")
            abi(out, db, objects)
        else:
            print("::warning::SKIP 25G342 KDK linked ABI and VA checks (input, platform, Xe, media). SDK builds still ran.", flush=True)
        run(*PY, "scripts/run_native_analyzer.py", "--objc")
