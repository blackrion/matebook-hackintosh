"""Offline platform and Apple SDK lookup. No index or output files."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
TOOLS = Path(__file__).resolve().parent
if str(TOOLS / "perf-suite") not in sys.path:
    sys.path.insert(0, str(TOOLS / "perf-suite"))
import probe_manifest as probes

KDKS = Path("/Library/Developer/KDKs")
FRAMEWORKS = "Kernel Metal IOKit QuartzCore IOSurface CoreVideo CoreAudio CoreImage CoreMedia VideoToolbox AppKit Foundation".split()
GRAPH = "Driver sources live in ../intelxe-mtl/; this lookup covers matebook14-native/, workspace scripts, and Apple SDK/KDK."
HEADERS = {".h", ".hpp", ".hxx", ".inc"}
SOURCE = HEADERS | {".py", ".cpp", ".c", ".m", ".mm", ".sh", ".dsl", ".patch",
                    ".md", ".json", ".plist", ".swift", ".metal"}


def query(*cmd):
    try:
        return subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL,
                                       timeout=5).strip() or None
    except (OSError, subprocess.SubprocessError):
        return None


def sdk_path():
    path = query("xcrun", "--sdk", "macosx", "--show-sdk-path")
    return Path(path).resolve() if path and Path(path).is_dir() else None


def headers(sdk, name):
    return sdk / "System/Library/Frameworks" / (name + ".framework") / "Headers"


def symbols(build, directory):
    if not build or not directory.is_dir():
        return []
    result = []
    for kit in sorted(directory.iterdir()):
        if not kit.name.startswith("KDK_") or not kit.name.endswith("_" + build + ".kdk") or not kit.is_dir():
            continue
        base = kit / "System/Library/Kernels"
        kernel = base / "kernel"
        dwarf = base / "kernel.dSYM/Contents/Resources/DWARF/kernel"
        result.append(dict(kdk=str(kit), kernel=str(kernel) if kernel.is_file() else None,
                           dwarf=str(dwarf) if dwarf.is_file() else None))
    return result


def inventory():
    build = query("sw_vers", "-buildVersion")
    sdk = sdk_path()
    return dict(macos=query("sw_vers", "-productVersion"), build=build,
                xnu=query("uname", "-v"), matching_kdks=symbols(build, KDKS),
                sdk=str(sdk) if sdk else None,
                sdk_version=query("xcrun", "--sdk", "macosx", "--show-sdk-version"),
                sdk_build=query("xcrun", "--sdk", "macosx", "--show-sdk-build-version"),
                headers={n: str(headers(sdk, n)) for n in FRAMEWORKS
                         if sdk and headers(sdk, n).is_dir()},
                platform=str(ROOT), driver=GRAPH)


def files(root, suffixes):
    for parent, dirs, names in os.walk(root):
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and d != "__pycache__")
        for name in sorted(names):
            path = Path(parent) / name
            if path.suffix in suffixes and not path.is_symlink() and path.is_file():
                yield path


def platform_files(root):
    for name in ("hacktion", "fastbuild"):
        path = root.parent / name
        if not path.is_symlink() and path.is_file():
            yield path
    yield from files(root, SOURCE)


def matches(paths, needle, limit):
    count = 0
    for path in paths:
        try:
            raw = path.read_bytes()
        except OSError as exc:
            print(exc, file=sys.stderr)
            continue
        if b"\0" in raw or needle not in raw:
            continue
        for number, line in enumerate(raw.split(b"\n"), 1):
            if needle in line:
                yield f"{path}:{number}: {line.decode('utf-8', 'replace').strip()}"
                count += 1
                if count == limit:
                    return


def _resolve_existing_dir(*candidates):
    for cand in candidates:
        if cand and Path(cand).is_dir():
            return Path(cand).resolve()
    return None


def _driver_compdb(workspace, sdk, clang, cxx, kernel_sdk=None, vulkan_include=None):
    xe_repo = workspace / "intelxe-mtl"
    if not xe_repo.is_dir():
        return
    ksdk = Path(kernel_sdk).resolve() if kernel_sdk else _resolve_existing_dir(
        os.environ.get("MACKERNELSDK"),
        xe_repo / "external/MacKernelSDK",
        workspace / ".devtools/prebuilt/MacKernelSDK",
    )
    vk_inc = Path(vulkan_include).resolve() if vulkan_include else _resolve_existing_dir(
        os.environ.get("MESA_INCLUDE"),
        xe_repo / "external/Vulkan-Headers/include",
        workspace / ".devtools/prebuilt/Vulkan-Headers/include",
    )

    def raw_entry(cwd, compiler, flags, src):
        return dict(directory=str(cwd), file=str(src),
                    arguments=[compiler, *flags, "-c", str(src)])

    if ksdk and (ksdk / "Headers").is_dir():
        obj_inc = workspace / ".devtools/build/obj"
        kext_base = [
            "-arch", "x86_64", "-std=c++17", "-g", "-fapple-kext",
            "-fno-exceptions", "-fno-rtti", "-fno-stack-protector",
            "-fno-builtin", "-fno-asynchronous-unwind-tables", "-mno-red-zone",
            "-nostdinc", "-DKERNEL", "-DKERNEL_PRIVATE", "-D__APPLE__", "-D__MACH__",
            f"-I{ksdk / 'Headers'}", "-mmacosx-version-min=10.6",
            "-DAPPLE_KEXT_ASSERTIONS=1", "-DDRIVER_PRIVATE", "-DAPPLE", "-DNeXT",
            "-fno-common", "-Wall", "-Wextra", "-Wno-unused-parameter",
            "-Wno-deprecated-declarations", "-O2", "-DINTELXE_DEBUG=0",
        ]
        if obj_inc.is_dir():
            kext_base.append(f"-I{obj_inc}")

        xe_dir = xe_repo / "kernel/IntelXe"
        for name in ("IntelXe.cpp", "xe_core.cpp", "xe_vram.cpp", "IntelXeClient.cpp",
                     "xe_probe.cpp", "xe_fd.cpp", "xe_platform.cpp",
                     "xe_uapi_args.cpp", "xe_aspm.cpp"):
            src = xe_dir / name
            if src.is_file():
                yield raw_entry(xe_dir, cxx, [*kext_base, f"-I{xe_dir}"], src)

        fb_dir = xe_repo / "kernel/IntelXeFB"
        for name in ("IntelXeFB.cpp", "IntelXeLink.cpp", "IntelXeEdid.cpp"):
            src = fb_dir / name
            if src.is_file():
                yield raw_entry(xe_dir, cxx, [*kext_base, f"-I{fb_dir}", f"-I{xe_dir}"], src)

        nm = xe_repo / "nullmoth"
        nmx_common = [
            "-arch", "x86_64", "-mmacosx-version-min=10.15", "-fapple-kext",
            "-mkernel", "-nostdinc", f"-I{ksdk / 'Headers'}",
            f"-I{nm / 'kexts/NVRM'}", f"-I{xe_dir / 'uapi'}",
            "-DKERNEL", "-DKERNEL_PRIVATE", "-DDRIVER_PRIVATE", "-DAPPLE", "-DNeXT",
            "-std=c++17", "-fno-rtti", "-fno-exceptions", "-fno-builtin", "-fno-common",
            "-Wall", "-Wno-unused-parameter", "-Wno-inconsistent-missing-override",
            "-Wno-unused-function", "-O2",
        ]
        accel_dir = nm / "kexts/NVRM/accel"
        accel_src = accel_dir / "nvrm-accel.cpp"
        if accel_src.is_file():
            yield raw_entry(
                accel_dir, cxx,
                [*nmx_common, f"-I{accel_dir}", f"-I{accel_dir / 'iofam'}",
                 f"-I{accel_dir / 're'}", "-DNMX_ACCEL", "-DNM_TAHOE",
                 "-DNMX_NOMETAL_FALLBACK"],
                accel_src,
            )
        agdc_dir = nm / "kexts/NVRMAGDC"
        agdc_src = agdc_dir / "nvrm-agdc.cpp"
        if agdc_src.is_file():
            yield raw_entry(
                agdc_dir, cxx,
                [*nmx_common, f"-I{agdc_dir}", f"-I{agdc_dir / 'iofam'}",
                 f"-I{agdc_dir / 're'}", "-DNMX_AGDC"],
                agdc_src,
            )

    plugin_dir = xe_repo / "nullmoth/plugin"
    if vk_inc and (plugin_dir / "NVMTLDevice.m").is_file():
        yield dict(
            directory=str(plugin_dir),
            file=str(plugin_dir / "NVMTLDevice.m"),
            arguments=[
                clang, "-isysroot", str(sdk), "-arch", "x86_64",
                "-mmacosx-version-min=15.0", "-fobjc-arc", "-O1",
                "-Wno-protocol", "-Wno-incomplete-implementation",
                "-Werror=unguarded-availability-new", f"-I{vk_inc}",
                f"-I{plugin_dir}", "-c", str(plugin_dir / "NVMTLDevice.m"),
            ],
        )
    if (plugin_dir / "air_dis.c").is_file():
        yield dict(
            directory=str(plugin_dir),
            file=str(plugin_dir / "air_dis.c"),
            arguments=[
                clang, "-isysroot", str(sdk), "-arch", "x86_64",
                "-mmacosx-version-min=15.0", "-O2", "-Wall", "-Wextra",
                "-c", str(plugin_dir / "air_dis.c"),
            ],
        )


def compdb(root, sdk, clang, cxx, include_drivers=False, kernel_sdk=None, vulkan_include=None):
    # Mirror verify.compile_tool and the host-only command in FLMHPlatform/build.sh.
    def entry(cwd, compiler, flags, src):
        return dict(directory=str(cwd), file=str(src),
                    arguments=[compiler, "-isysroot", str(sdk), *flags, "-c", str(src)])

    for src in sorted((root / "tools").glob("*/*.[cm]")):
        flags = probes.compiler_args(src)[1:]
        yield entry(root, clang, flags, src)
    driver = root / "drivers/FLMHPlatform"
    yield entry(driver, cxx, ["-I.", "-Wall", "-Werror", "-std=c++17"],
                driver / "tests/test_flmh_platform.cpp")
    if include_drivers:
        yield from _driver_compdb(
            root.parent, sdk, clang, cxx,
            kernel_sdk=kernel_sdk, vulkan_include=vulkan_include,
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=GRAPH)
    commands = parser.add_subparsers(dest="command")
    commands.add_parser("inventory", help="macOS, SDK, KDK and XNU paths (JSON)")
    cdb = commands.add_parser("compdb", help="emit compile_commands.json to stdout or workspace root")
    cdb.add_argument("--all", action="store_true", dest="include_drivers",
                     help="include intelxe-mtl kexts and NVMTLDriver unity TU")
    cdb.add_argument("--write", nargs="?", const=str(ROOT.parent / "compile_commands.json"),
                     help="write board entries to a file, or include native-* when writing the workspace database")
    find = commands.add_parser("find", help="case-sensitive literal search")
    find.add_argument("text")
    find.add_argument("--all", action="store_true", help="also search intelxe-mtl/ sources")
    find.add_argument("--framework", choices=FRAMEWORKS, action="append")
    find.add_argument("--sdk", action="store_true", help="all listed SDK frameworks")
    find.add_argument("--limit", type=int, default=30)
    args = parser.parse_args()
    if args.command in (None, "inventory"):
        print(json.dumps(inventory(), indent=2, ensure_ascii=False))
    elif args.command == "compdb":
        sdk = sdk_path()
        clang, cxx = (query("xcrun", "--sdk", "macosx", "--find", c)
                      for c in ("clang", "clang++"))
        if not (sdk and clang and cxx):
            parser.error("macOS SDK and clang/clang++ required")
        rows = list(compdb(ROOT, sdk, clang, cxx, include_drivers=args.include_drivers))
        payload = json.dumps(rows, indent=2) + "\n"
        if args.write:
            out_path = Path(args.write).expanduser().resolve()
            allowed_root = ROOT.parent / "compile_commands.json"
            if out_path == allowed_root:
                sys.path.insert(0, str(ROOT.parent / "scripts"))
                from gen_native_cdb import generate
                generate(references=rows)
                return 0
            tmp_root = Path("/tmp").resolve()
            if tmp_root not in out_path.parents and (ROOT.parent / ".devtools").resolve() not in out_path.parents:
                parser.error("--write must target workspace compile_commands.json, .devtools/*, or /tmp/*")
            out_path.parent.mkdir(parents=True, exist_ok=True)
            tmp_path = out_path.with_name(f".{out_path.name}.{os.getpid()}.tmp")
            tmp_path.write_text(payload, encoding="utf-8")
            os.replace(tmp_path, out_path)
            print(f"wrote {len(rows)} entries to {out_path}")
        else:
            sys.stdout.write(payload)
    else:
        if args.limit < 1 or not args.text or "\n" in args.text:
            parser.error("positive limit and non-empty single-line text required")
        paths = platform_files(ROOT)
        if getattr(args, "all", False) and (ROOT.parent / "intelxe-mtl").is_dir():
            paths = list(paths) + list(files(ROOT.parent / "intelxe-mtl", SOURCE))
        if args.sdk or args.framework:
            sdk = sdk_path()
            if not sdk:
                parser.error("macOS SDK unavailable")
            roots = [headers(sdk, n) for n in args.framework or FRAMEWORKS]
            for path in roots:
                if not path.is_dir():
                    print("missing:", path, file=sys.stderr)
            paths = (p for path in roots for p in files(path, HEADERS))
        found = False
        for hit in matches(paths, args.text.encode(), args.limit):
            print(hit)
            found = True
        return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main())
