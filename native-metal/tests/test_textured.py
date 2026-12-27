# SPDX-License-Identifier: MIT
"""Check bindings and linkage offline, before allowing the live draw."""
from pathlib import Path
import subprocess
import sys
import tempfile


def main(exe, library):
    data = Path(library).read_bytes()
    cases = [
        (b"air.sample_texture_2d.v4f32", b"air.sample_texture_2d.v4i32"),
        (b"texture2d<float, sample>", b"texture2d<float, write >"),
        (b"generated(2uvDv2_f)", b"generated(2xyDv2_f)"),
    ]
    with tempfile.TemporaryDirectory(dir=Path(library).parent) as tmp:
        path = Path(tmp) / "invalid.metallib"
        for old, new in cases:
            if old not in data or len(old) != len(new):
                raise ValueError(f"unexpected AIR fixture for {old!r}")
            path.write_bytes(data.replace(old, new, 1))
            result = subprocess.run([exe, "--textured", path, "--offline"],
                                    capture_output=True, text=True, timeout=10)
            if result.returncode != 1 or "Graphics compilation failed" not in result.stderr:
                raise RuntimeError(f"expected rejection of {new!r}: {result}")
    print("Rejected unknown AIR call, incompatible texture and unmatched varying")


if __name__ == "__main__":
    main(*sys.argv[1:])
