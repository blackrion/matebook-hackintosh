# SPDX-License-Identifier: MIT
"""Build kernel constants only from byte-for-byte reviewed 25G342 images."""
from hashlib import sha256
from pathlib import Path
import os
import sys
import tempfile

approved = {
    "vector.state": "aec8aa4cf81eb8efe590c27933a431037ee7ae5544d3df501bca7e12887360d5",
    "triangle.state": "fec197c1edfc7e0e7b5e038e72bf4817ce588cd9b75d451abca02209b36c1c7e",
    "reflected7.bin": "a362be61417a4efa09f862306c8c45fa83f4881af103c23b8545116a012a5dc2",
    "reflected8.bin": "69c3527a640aa983930b4b0be0dfe12e4db8433fb0f09a6392bb263f42da9800",
    "reflected9.bin": "e8807a8f7572cb0246ab68fb5ffc68b3ccccbe41c85f6e36b0d962b92520b798",
    "reflected10.bin": "63c78fef4e73f6a2cd22f18bd6c32db02f35b69806b692a60c2dc05f22a67e62",
}
out = []
for i, (name, digest) in enumerate(approved.items()):
    data = (Path("build") / name).read_bytes()
    if i >= 2:  # packet, ISA, binding tables, skip writable sync, pointer state
        data = data[:16384] + data[20480:24576]
    if sha256(data).hexdigest() != digest:
        raise SystemExit(f"Unreviewed Xe profile {name}")
    out.append(f"static constexpr unsigned char image{i}[] = {{")
    out.extend(",".join(map(str, data[j:j+32])) + "," for j in range(0, len(data), 32))
    out.append("};")
header = Path("build/sealed.inc")
content = ("\n".join(out) + "\n").encode()
if sys.argv[1:] not in ([], ["--check"]):
    raise SystemExit("usage: sealed_profiles.py [--check]")
if not header.is_file() or header.read_bytes() != content:
    if sys.argv[1:]:
        raise SystemExit("stale sealed.inc: rebuild with native-kext/scripts/build_offline_fixtures.sh")
    with tempfile.NamedTemporaryFile(dir=header.parent, delete=False) as stream:
        stream.write(content)
    os.replace(stream.name, header)
