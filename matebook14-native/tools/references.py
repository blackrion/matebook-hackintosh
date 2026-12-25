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


def compdb(root, sdk, clang, cxx):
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


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=GRAPH)
    commands = parser.add_subparsers(dest="command")
    commands.add_parser("inventory", help="macOS, SDK, KDK and XNU paths (JSON)")
    commands.add_parser("compdb", help="emit compile_commands.json to stdout")
    find = commands.add_parser("find", help="case-sensitive literal search")
    find.add_argument("text")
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
        print(json.dumps(list(compdb(ROOT, sdk, clang, cxx)), indent=2))
    else:
        if args.limit < 1 or not args.text or "\n" in args.text:
            parser.error("positive limit and non-empty single-line text required")
        paths = platform_files(ROOT)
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
