# SPDX-License-Identifier: MIT
"""Opt-in for a separately reviewed, digest-pinned VA binary in START=1."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys


def verify(bundle, approved):
    binary = bundle / "Contents/MacOS/XeVADriver"
    if (bundle.name != "XeVADriver.bundle" or bundle.is_symlink() or
            any(p.is_symlink() for p in bundle.rglob("*")) or not binary.is_file()):
        raise ValueError("invalid VA bundle layout")
    if hashlib.sha256(binary.read_bytes()).hexdigest() != approved:
        raise ValueError("expected SHA-256 of independently qualified VA binary")
    subprocess.run(["codesign", "--verify", "--strict", bundle], check=True)
    subprocess.run(["lipo", binary, "-verify_arch", "x86_64"], check=True)
    subprocess.run([sys.executable, "-B", "../native-media/abi/25G342/discovery.py", bundle],
                   check=True, stdout=sys.stderr)
    subprocess.run(["xcrun", "clang", "-Wall", "-Wextra", "-Werror", "-arch", "x86_64",
                    "tests/va_factory.c", "-o", "build/va-factory"], check=True)
    subprocess.run(["build/va-factory", binary.resolve()], check=True, stdout=sys.stderr, timeout=15)
    return 1


if __name__ == "__main__":
    enabled = {"0": False, "1": True}[os.getenv("XE_ENABLE_VA", "0")]
    print(verify(Path(os.environ["XE_VA_BUNDLE"]), os.environ["XE_VA_APPROVED_SHA256"])
          if enabled else 0)
