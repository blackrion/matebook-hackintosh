# SPDX-License-Identifier: MIT
"""Offline native-* checks. Build into a disposable directory, never stage or load drivers."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import redirect_stdout
import fcntl
import json
import os
import plistlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from threading import Lock
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT/"scripts"))
from gen_native_cdb import MODULES, compile_command, generate, kernel, macos_sdk, missing_dependency, source_files

KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
PY = [sys.executable, "-B"]
XE_BUILD = ROOT/"native-kext/build"
XE_BATCHES = ("triangle.dw", "vector.dw", "triangle.state", "vector.state", "copy.dw",
              "linear.dw", "tiled.dw", "plain.dw", *(f"reflected{i}.bin" for i in range(7, 11)))


def run(*cmd, cwd=ROOT, quiet=False):
    # Propagate the JSON gate's redirected progress stream to child processes.
    stream = sys.stderr if sys.stdout is sys.stderr else None
    subprocess.run(cmd, cwd=cwd, check=True, stdout=subprocess.DEVNULL if quiet else stream)


def affected_modules(paths):
    selected = set()
    for path in paths:
        path = os.fspath(path)
        parts = Path(path).parts
        if not parts:
            continue
        if path in ("native-platform/scripts/native_build.sh", "matebook14-native/tools/references.py"):
            return set(MODULES)
        if path.startswith("native-metal/patches/") or path in ("native-metal/scripts/mesa_brw.py",
                                                                "native-metal/scripts/requirements.txt"):
            selected.update(("native-kext", "native-media"))
        if path.startswith("native-metal/") and (
                path.endswith((".h", ".hpp", ".inc", ".metal")) or
                path.startswith(("native-metal/air/", "native-metal/compiler/")) or
                path == "native-metal/xe_submit/generic_encoder.c"):
            selected.add("native-kext")
        if parts[0] in MODULES:
            selected.add(parts[0])
        elif (parts[0] in ("hacktion", "scripts") or
              parts[:3] == ("matebook14-native", "tools", "hacktion_lib")):
            return set(MODULES)
        elif path.startswith("intelxe-mtl/firmware/"):
            selected.add("native-kext")
        elif path.startswith("matebook14-native/tools/native-bringup/gva-abi/"):
            selected.update(("native-media", "native-kext"))
    return selected


def changed_paths():
    # --no-renames reports both old and new modules, including staged moves.
    raw = subprocess.check_output(["git", "status", "--porcelain=v1", "-z",
                                   "--no-renames", "--untracked-files=all"], cwd=ROOT)
    return [os.fsdecode(row[3:]) for row in raw.split(b"\0") if row]


def changed_modules():
    return affected_modules(changed_paths())


def check_sources(modules):
    def syntax(path):
        if path.suffix == ".py":
            compile(path.read_bytes(), str(path), "exec")
        else:
            subprocess.run(["/bin/bash", "-n", path], check=True, timeout=5)

    # The platform verifier also checks its required scripts. Check each once here.
    paths = (p for mod in modules for p in source_files(ROOT/mod, (".py", ".sh")))
    with ThreadPoolExecutor(4) as pool:
        results = pool.map(syntax, paths)
        run(*PY, "-c", "from scripts.verify_native_all import source_metadata, HERE\n"
            f"for group in {[m[7:] for m in modules]}: source_metadata(group, HERE.parent)", cwd=ROOT/"native-platform")
        list(results)  # Propagate syntax errors from workers.


def host_tests(out, db, fast, submit, module):
    def host(p):
        if not kernel(p):
            return submit(p)
        flags = ["-arch", "x86_64", "-Wall", "-Wextra", "-Werror", "-O2", "-std=c++17"]
        if p.parts[0] == "native-kext":
            flags.append("-DXE_ALLOW_LIVE_HW_START=1")
        return submit(p, ["clang++", *flags, "-c", str(p)], "host")

    def test(name, files, frameworks=(), params=()):
        paths = list(map(Path, files))
        if paths[0].parts[0] != module:
            return
        objects = [host(p) for p in paths]
        exe = out/name
        run("clang++", "-arch", "x86_64", *(job.result() for job in objects),
            *(a for f in frameworks for a in ("-framework", f)), "-o", exe)
        run(exe, *params, cwd=out, quiet=True)
        print("PASS", name, flush=True)

    test("platform", ["native-platform/flmh-trim/sim.cpp"])
    for name in (["keyboard"] if fast else ["keyboard", "sim", "mt2"]):
        files = [f"native-input/tests/{name}.cpp", "native-input/keyboard/Set1.cpp"]
        if name != "keyboard":
            files.extend(p for p in db if p.parts[:2] == ("native-input", "core"))
        test(name, files, ["CoreFoundation", "IOKit"] if name == "mt2" else [])
    test("binding", ["native-kext/tests/binding.cpp", "native-kext/XeGraphics/hw/MTL.cpp",
                     "native-kext/XeGraphics/hw/Hardware.cpp"])
    test("ioaccel", ["native-kext/tests/ioaccel.c", "native-kext/XeMTLDriver/IOAccel.c"], ["IOKit"])
    test("texture_transfer", ["native-kext/tests/texture_transfer.c"])
    groups = ["test", "test_vecs vecs", "test_dpb dpb", "test_c1 xe_lpm", "test_hcp hevc_hcp",
              "test_encode encode_pak", "test_encode_session encode_session encode_pak", "test_avp_vebox av1_avp vebox",
              "test_pipeline xe_lpm hevc_hcp av1_avp vecs encode_session encode_pak"]
    for group in groups[:1] if fast else groups:
        test(group.split()[0], ["native-media/vdbox/"+n+".c" for n in group.split()])
    if module == "native-metal" and fast:
        host(Path("native-metal/air/metallib.c")).result()
        print("PASS native-metal AIR compile")
        return
    if fast:
        return
    if module == "native-metal":
        metal_tests(out, test)
    if module != "native-kext":
        return
    # M1 reads build/*.dw and *.state relative to the disposable test directory.
    (out/"build").mkdir(exist_ok=True)
    for name in XE_BATCHES:
        shutil.copyfile(XE_BUILD/name, out/"build"/name)
    core = [p for p in db if p.parts[0] == "native-kext" and kernel(p) and p.parent.name in ("core", "hw")]
    for p in db:
        if p.parts[:2] == ("native-kext", "tests") and p.suffix == ".cpp" and p.stem != "binding":
            files = [p, *core, "native-kext/XeMTLDriver/IOAccel.c"]
            if p.stem == "m1":
                files.append("native-kext/XeMTLDriver/Native.c")
            test(p.stem, files, ["IOKit"])


def metal_tests(out, test):
    if subprocess.run(["xcrun", "-sdk", "macosx", "metal", "--version"], capture_output=True).returncode == 0:
        run("xcrun", "-sdk", "macosx", "metal", "-c", "native-metal/tests/vec_add.metal", "-o", out/"vec.air")
        run("xcrun", "-sdk", "macosx", "metallib", out/"vec.air", "-o", out/"vec.metallib")
        test("metallib", ["native-metal/tests/test_metallib.c", "native-metal/air/metallib.c",
                          "native-metal/air/air_bc.c"], params=[out/"vec.metallib"])
    else:
        print("SKIP vec_add metallib fixture (Metal toolchain missing)")


def input_abi(out, db, objects):
    # The upstream input verifier uses a relative build/ path. Isolate it.
    (out/"build").mkdir(exist_ok=True)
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


def platform_abi(out, db, objects):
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


def xe_abi(out, db, objects):
    xe = out/"native-kext"
    xe.mkdir(exist_ok=True)
    enabled = "-DXE_ALLOW_LIVE_HW_START=1" in db[Path("native-kext/XeGraphics/XeGraphics.cpp")]
    build = Path("isolated" if enabled else "build")
    (xe/build).mkdir(exist_ok=True)
    # The ABI verifier cross-checks XeGraphics' MetalPluginClassName against the bundle.
    (xe/"XeMTLDriver").symlink_to(ROOT/"native-kext/XeMTLDriver")
    for name in ("XeGraphics", "XeFramebuffer"):
        (xe/name).symlink_to(ROOT/"native-kext"/name)
        p = Path("native-kext")/name/(name+".cpp")
        run(*db[p][:-2], "-S", p, "-o", xe/build/(name+".s"))
    for p, obj in objects.items():
        if p.parts[0] == "native-kext" and kernel(p) and p.parent.name in ("core", "hw"):
            shutil.copy(obj, xe/build/(p.stem+".o"))
    run(*PY, ROOT/"native-kext/abi/25G342/verify.py", KDK, build, cwd=xe)


def gate(args):
    start = time.monotonic()
    checks = {}
    modules = set()
    analyzed = set()

    def check(name, action):
        before = time.monotonic()
        try:
            action()
        except (Exception, SystemExit) as exc:
            checks[name] = dict(status="failed", error=str(exc))
        else:
            checks[name] = dict(status="passed")
        checks[name]["seconds"] = round(time.monotonic()-before, 3)
        return checks[name]["status"] == "passed"

    def changed():
        paths = changed_paths()
        modules.update(affected_modules(paths))
        if not modules:
            print("No native changes")
            return
        verify_modules(args, modules, analyze=False)
        suffixes = {".c", ".cc", ".cpp", ".cxx", ".m", ".mm", ".h", ".hh", ".hpp", ".hxx", ".inc"}
        changed_sources = (p for p in paths if Path(p).suffix.lower() in suffixes)
        analyzed.update(affected_modules(changed_sources))

    with redirect_stdout(sys.stderr if args.json else sys.stdout):
        passed = (check("cdb", lambda: run(*PY, "scripts/gen_native_cdb.py", "--check")) and
                  check("ast", lambda: run(*PY, "scripts/run_native_ast_lint.py", "--strict")) and
                  check("anti_drift", lambda: run(*PY, "scripts/check_anti_drift.py")) and
                  check("changed", changed))
        if passed:
            if analyzed:
                check("analyzer", lambda: analyze_modules(analyzed))
            else:
                checks["analyzer"] = dict(status="skipped", reason="no affected C-family sources")
    failed = any(c["status"] == "failed" for c in checks.values())
    for name, result in checks.items():
        if "error" in result:
            print(name, result["error"], file=sys.stderr)
    status = "failed" if failed else "passed"
    seconds = round(time.monotonic()-start, 3)
    if args.json:
        print(json.dumps(dict(status=status, seconds=seconds, modules=sorted(modules),
                              analyzed=sorted(analyzed), checks=checks)))
    else:
        print(f"Native gate {status} ({seconds}s)")
    return int(failed)


def analyze_modules(modules):
    run(*PY, "scripts/run_native_analyzer.py", "--strict",
        *(arg for m in sorted(modules) for arg in ("--module", m)))


def run_native(args):
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    os.environ["PATH"] += os.pathsep + str(Path.home()/".local/bin")
    if getattr(args, "gate", False):
        if args.changed or args.fast or args.codeql or args.profile or args.all_tests:
            raise SystemExit("--gate must be used alone or with --json")
        return gate(args)
    if getattr(args, "json", False):
        raise SystemExit("--json requires --gate")
    if getattr(args, "profile", False):
        if args.changed or args.fast or args.codeql or args.all_tests:
            raise SystemExit("--profile must be used alone")
        return run(*PY, "scripts/bench_toolchain.py")
    if getattr(args, "all_tests", False):
        if args.changed or args.fast or args.codeql:
            raise SystemExit("--all-tests must be used alone")
        return run(*PY, "scripts/run_repo_tests_fast.py")
    modules = set(MODULES)
    if args.changed:
        if args.fast or args.codeql:
            raise SystemExit("--changed cannot be combined with --fast or --codeql")
        modules = changed_modules()
        if not modules:
            print("No native changes")
            return
        print("Changed:", *sorted(modules), flush=True)
    if not args.codeql:
        run(*PY, "scripts/run_native_ast_lint.py", "--strict")
        run(*PY, "scripts/check_anti_drift.py")
    verify_modules(args, modules)


def verify_modules(args, modules, analyze=True):
    if args.fast or "native-kext" not in modules:
        return build_modules(args, modules, analyze)
    XE_BUILD.mkdir(exist_ok=True)
    lock = os.open(XE_BUILD, os.O_RDONLY)
    try:
        fcntl.flock(lock, fcntl.LOCK_SH)
        if not all((XE_BUILD/name).is_file() for name in ("sealed.inc", "m1_air.inc", *XE_BATCHES)):
            # The generator owns the exclusive lock. Do not wait for it as a reader.
            fcntl.flock(lock, fcntl.LOCK_UN)
            run("bash", "native-kext/scripts/build_offline_fixtures.sh")
            fcntl.flock(lock, fcntl.LOCK_SH)
        run(*PY, "scripts/sealed_profiles.py", "--check", cwd=XE_BUILD.parent)
        return build_modules(args, modules, analyze)
    finally:
        os.close(lock)


def build_modules(args, modules, analyze):
    cache = None if args.codeql or os.getenv("HACKTION_NO_CCACHE") == "1" else shutil.which("ccache")
    print("native compiler cache:", cache or "disabled", flush=True)
    # Smoke tests need only the SDK. No clangd database, firmware or BRW discovery.
    sdk = macos_sdk() if args.fast else None
    db = {} if args.fast else {Path(e["file"]): e["arguments"] for e in generate(modules=modules)
                              if Path(e["file"]).parts[0] in modules}
    if args.changed:
        generate(check=True)
    with tempfile.TemporaryDirectory(prefix="hacktion-native-") as tmp:
        out = Path(tmp)

        def compile_one(p, command, kind="unit"):
            obj = out/(kind+"-"+"-".join(p.parts)+".o")
            run(*([cache] if cache else []), *command, "-o", obj)
            return obj

        # Share one future per command for this invocation. Host versions of kernel
        # sources carry different flags and must never reuse a Kext object.
        submitted = {}
        lock = Lock()

        def submit(p, command=None, kind="unit"):
            if command is None:
                command = compile_command(p, sdk) if args.fast else db[p]
            with lock:
                key = tuple(command)
                if key not in submitted:
                    submitted[key] = compiler.submit(compile_one, p, command, kind)
                return submitted[key]

        def platform_tests():
            run(*PY, "scripts/run_repo_tests_fast.py", "-s", "native-platform", "-j", "4")
            run(*PY, "native-platform/acpi/verify_minimal_set.py", quiet=True)

        def compile_module(module):
            units = []
            skipped = Counter()
            for p, command in db.items():
                if p.parts[0] != module or (args.codeql and p.suffix in (".m", ".mm")):
                    continue
                reason = missing_dependency(p, command)
                if reason:
                    skipped[reason] += 1
                else:
                    units.append(p)
            for reason, count in skipped.items():
                print(f"::warning::SKIP {count} units requiring {reason}", flush=True)
            if module == "native-kext" and "-DXE_ALLOW_LIVE_HW_START=0" in db[Path("native-kext/XeGraphics/XeGraphics.cpp")]:
                print("::warning::GuC CSS unavailable, checking disabled Xe startup configuration")
            pending = [submit(p) for p in units]
            objects = {p: job.result() for p, job in zip(units, pending)}
            print(f"Compiled {len(objects)} {module} units", flush=True)
            if linked and module in abi_checks:
                abi_checks[module](out, db, objects)

        abi_checks = {"native-input": input_abi, "native-platform": platform_abi, "native-kext": xe_abi}
        linked = (not args.fast and not args.codeql and KDK.is_dir() and
                  subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip() == "25G342")
        # Keep compiler concurrency bounded across all modules. Coordinators
        # may wait for compile jobs, so they must never occupy compiler slots.
        with ThreadPoolExecutor(8) as compiler, ThreadPoolExecutor(2*len(modules)+4) as pool:
            jobs = []
            if not args.codeql:
                jobs.append(pool.submit(check_sources, modules))
                jobs.extend(pool.submit(host_tests, out, db, args.fast, submit, m) for m in modules)
                if not args.fast:
                    if "native-platform" in modules:
                        jobs.append(pool.submit(platform_tests))
                    if analyze and modules:
                        jobs.append(pool.submit(analyze_modules, modules))
                    if linked and modules.intersection(("native-kext", "native-media")):
                        for module in ("native-kext", "native-media", "matebook14-native"):
                            (out/module).mkdir()
                        for sub in ("scripts", "tests"):
                            (out/"native-kext"/sub).symlink_to(ROOT/"native-kext"/sub)
                        (out/"native-kext/build").mkdir()
                        (out/"native-media/abi").symlink_to(ROOT/"native-media/abi")
                        (out/"matebook14-native/tools").symlink_to(ROOT/"matebook14-native/tools")
                        jobs.append(pool.submit(run, *PY, "tests/va_contract.py", cwd=out/"native-kext"))
                    if not linked:
                        print("::warning::SKIP 25G342 KDK linked ABI and VA checks")
            if not args.fast:
                jobs.extend(pool.submit(compile_module, m) for m in MODULES if m in modules)
            for job in jobs:
                job.result()
