"""Offline validation. No GUI, deployment, network or firmware inputs."""

import argparse, json, os, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)
sys.path.insert(0, str(ROOT / "tools/perf-suite"))
import probe_manifest as probes
board = Path("board/flmh-2024")
oc = board / "opencore"
sys.path.insert(0, str(oc.resolve()))
from gen_efi_config import compose


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def compile_tool(src):
    out = tmp / probes.product(src)
    run(*probes.compile_command(src, out))
    print("compiled", out.name)
    return out


def check_docs():
    for doc in ROOT.rglob("*.md"):
        for link in re.findall(r"\]\(([^)]+)\)", doc.read_text()):
            if "://" not in link and not (doc.parent / link.split("#")[0]).exists():
                raise ValueError((doc, link))
    for path in ROOT.rglob("*"):
        if ".git" in path.parts or not path.is_file():
            continue
        raw = path.read_bytes()
        if (
            path.suffix.lower() in {".aml", ".ucode", ".efi", ".bin", ".o", ".zip"}
            or b"\0" in raw
        ):
            raise ValueError(path)
        if path.suffix == ".py":
            compile(raw, str(path), "exec")
        if path.suffix == ".json":
            json.loads(raw)
        if path.suffix == ".plist":
            run("plutil", "-lint", path)
        if path.suffix == ".patch":
            run("git", "apply", "--stat", path, stdout=subprocess.DEVNULL)
    print("source and links OK")


parser = argparse.ArgumentParser()
parser.add_argument(
    "--live", action="store_true", help="also run non-window hardware probes"
)
parser.add_argument(
    "--bin-dir",
    type=Path,
    help="create a new /tmp/matebook14-native-* directory with compiled probes",
)
args = parser.parse_args()
build_root = os.environ.get("OUT_DIR")
if build_root:
    build_root = Path(build_root).resolve()
    if build_root.parent != Path("/tmp").resolve() or not (
        build_root.name.startswith("matebook14-native-") or build_root.name in ("matebook14-ab-build", "s0ix-worktree-out")
    ):
        parser.error("isolated temporary OUT_DIR required")
    build_root.mkdir(mode=0o700, exist_ok=True)
with tempfile.TemporaryDirectory(
    prefix="matebook14-native-verify-", dir=build_root or "/tmp"
) as temp:
    tmp = Path(temp)
    os.environ.update(
        PATH=str(Path.home() / ".local/bin") + ":" + os.environ["PATH"],
        TMPDIR=temp,
        OUT_DIR=str(build_root or tmp / "driver"),
        PYTHONDONTWRITEBYTECODE="1",
        CLANG_MODULE_CACHE_PATH=str(tmp / "modules"),
    )
    run(sys.executable, "-B", board / "acpi/build_acpi.py", tmp / "acpi")
    import plistlib

    for profile in sorted((oc / "profiles").glob("*.json")):
        path = tmp / (profile.stem + ".plist")
        path.write_bytes(plistlib.dumps(compose(profile.stem)))
        run("ocvalidate", path)
    if build_root and build_root.name == "s0ix-worktree-out":
        # The standalone driver builder only accepts matebook14-* output paths.
        # Run its host test in this isolated directory without changing that guard.
        if any(os.getenv(k) for k in ("LILU", "MKSDK", "VSMC_SDK")):
            parser.error("SDK link requires a matebook14-native-* build root")
        driver = ROOT / "drivers/FLMHPlatform"
        run("clang++", "-I.", "-Wall", "-Werror", "-std=c++17",
            "tests/test_flmh_platform.cpp", "-o", tmp / "test", cwd=driver)
        run(tmp / "test")
    else:
        run("bash", "drivers/FLMHPlatform/build.sh")
    sources = {Path("tools") / path for path in probes.SOURCES.values()}
    if sources != set(Path("tools").glob("*/*.[cm]")):
        raise ValueError("probe manifest and tool sources differ")
    tools = [compile_tool(src) for src in sorted(sources)]
    for key, flag in [("drag", "--headless-check"), ("hid", "--self-check"), ("audio", "--self-check")]:
        name = probes.product(probes.source_path(key))
        result = json.loads(subprocess.check_output([tmp / name, flag]))
        if key == "audio":
            if not (result["synthetic"] and result["late"] == 1 and result["cycles"] == 1000
                    and result["overloads"] == 0 and result["period_p99_us"] <= result["period_p999_us"]
                    and abs(result["max_deviation_us"] - result["period_us"]) < 1):
                raise ValueError(result)
        print(result)
    run(sys.executable, "-B", "drivers/integrations/trust/audit.py")
    run(sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests", "-v")
    check_docs()
    if args.live:
        for key in ("memory", "pixel", "gpu", "audio"):
            run(tmp / probes.product(probes.source_path(key)), "--quick", "--json")
        for name in ("scheduler_qos_bench", "ui_smoothness_6layer"):
            run(
                sys.executable,
                "-B",
                Path("tools/perf-suite") / (name + ".py"),
                "--quick",
                "--json",
            )
    if args.bin_dir:
        import shutil

        target = args.bin_dir.resolve()
        if target.parent != Path("/tmp").resolve() or not target.name.startswith(
            "matebook14-native-"
        ):
            parser.error("isolated temporary directory required")
        target.mkdir(mode=0o700)
        for tool in tools:
            shutil.copy2(tool, target)
print("PASS offline")
