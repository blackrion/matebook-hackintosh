"""Build from immutable Git objects in a private, disposable staging directory."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
OUT = Path("/tmp/s0ix-worktree-out")
LOCK = json.loads((HERE.parent / "dependencies.lock.json").read_text())
PATCH = HERE / "s0ix-mtl-flmh.patch"
PATCH_SHA = "44a8f3391aab40f81dc695b0c6db7bdb400d24e1e330040397622d793377252f"
VERSION = "0.11.3"
NAME = "S0ixStandby.kext"
MARKERS = ("15b7:5017 SN740 D0 pre-notify", "s0ixl12noclkpm", "s0ixtpmidle",
           "D0 skipped: need MTL", "FLMH LPCB not verified",
           "FLMH PEPD identity mismatch", "restore unconfirmed; new override blocked",
           "PME status at wake", "SATA link PM", "EC replay result",
           "Last cycle resumed from hibernation")


def output(*cmd, cwd=None):
    return subprocess.check_output(cmd, cwd=cwd, text=True).strip()


def prepare():
    OUT.mkdir(mode=0o700, exist_ok=True)
    if OUT.is_symlink() or OUT.stat().st_uid != os.getuid() or OUT.stat().st_mode & 0o022:
        raise ValueError("unsafe output directory")
    os.environ.update(TMPDIR=str(OUT), GIT_NO_REPLACE_OBJECTS="1",
                      CLANG_MODULE_CACHE_PATH=str(OUT / "modules"))


def export(repo, key, dest):
    spec = LOCK[key]
    rev = spec.get("commit") or spec["revision"]
    if not repo.exists():
        if repo not in (OUT / "src", OUT / "sdk"):
            raise ValueError("explicit source directory must already exist")
        subprocess.run(["git", "clone", "--no-checkout", spec["url"], repo], check=True)
        subprocess.run(["git", "-C", repo, "checkout", "--detach", rev], check=True)
    if output("git", "rev-parse", "HEAD", cwd=repo) != rev:
        raise ValueError(f"{key} HEAD must be {rev}")
    dest.mkdir()
    archive = subprocess.check_output(["git", "archive", rev], cwd=repo)
    subprocess.run(["tar", "-xf", "-"], cwd=dest, input=archive, check=True)
    return rev


def verify(bundle):
    info = bundle / "Contents/Info.plist"
    exe = bundle / "Contents/MacOS/S0ixStandby"
    output("plutil", "-lint", info)
    data = plistlib.loads(info.read_bytes())
    if (data["CFBundleIdentifier"], data["CFBundleVersion"], data["CFBundleExecutable"],
        data["CFBundlePackageType"]) != ("com.labrouss.S0ixStandby", VERSION, "S0ixStandby", "KEXT"):
        raise ValueError("wrong bundle metadata")
    output("codesign", "--verify", "--deep", "--strict", bundle)
    raw = exe.read_bytes()
    if (output("lipo", "-archs", exe) != "x86_64" or "KEXTBUNDLE" not in output("otool", "-hv", exe)
            or not any(line.endswith(" D _kmod_info") for line in output("nm", exe).splitlines())
            or len(output("otool", "-L", exe).splitlines()) != 1
            or not all(m.encode() in raw for m in MARKERS)):
        raise ValueError("unexpected Mach-O or missing FLMH markers")
    uuid = output("dwarfdump", "--uuid", exe).split()
    if not uuid or uuid[0] != "UUID:":
        raise ValueError("missing UUID")
    return dict(uuid=uuid[1], version=VERSION, sha256=hashlib.sha256(raw).hexdigest(),
                markers=MARKERS, info_sha256=hashlib.sha256(info.read_bytes()).hexdigest())


def build(src, sdk):
    prepare()
    if hashlib.sha256(PATCH.read_bytes()).hexdigest() != PATCH_SHA:
        raise ValueError("patch changed")
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        work = Path(tmp) / "work"
        rev = export(src, "S0ix", work)
        sdk_rev = export(sdk, "MacKernelSDK", Path(tmp) / "sdk")
        if (work / "VERSION").read_text().strip() != VERSION:
            raise ValueError("unexpected version")
        subprocess.run(["git", "apply", "--whitespace=error", PATCH], cwd=work, check=True)
        subprocess.run(["make", "-j4", "DEBUG=", "SDK=../sdk", "GITREV=" + rev],
                       cwd=work, check=True, env={k: os.environ[k] for k in
                       ("PATH", "HOME", "TMPDIR", "CLANG_MODULE_CACHE_PATH")})
        bundle = work / "build/Release" / NAME
        output("codesign", "-s", "-", "--force", "--timestamp=none", bundle)
        report = verify(bundle)
        target = OUT / NAME
        if target.exists():
            target.rename(Path(tmp) / "previous")
        bundle.rename(target)
        print(json.dumps(dict(report, revision=rev, sdk=sdk_rev, patch=PATCH_SHA)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=OUT)
    parser.add_argument("--src", type=Path)
    parser.add_argument("--sdk", type=Path)
    args = parser.parse_args()
    OUT = args.out.absolute()
    if OUT.parent.resolve() != Path("/tmp").resolve() or OUT.name == "..":
        parser.error("--out must be a dedicated directory directly under /tmp")
    build(args.src or OUT / "src", args.sdk or OUT / "sdk")
