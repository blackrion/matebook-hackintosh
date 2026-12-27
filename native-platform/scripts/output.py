# SPDX-License-Identifier: MIT
"""Private reports, atomically replaced even when a previous report exists."""
import os
from pathlib import Path
import stat
import tempfile

BASE = Path("/tmp/native-platform-audit")


def private(path=BASE):
    path.mkdir(mode=0o700, exist_ok=True)
    st = path.lstat()
    if st.st_uid != os.getuid() or st.st_mode != stat.S_IFDIR | 0o700:
        raise ValueError(f"Expected private owned directory {path}")
    return path


def publish(path, text):
    with tempfile.NamedTemporaryFile(mode="w", dir=private(path.parent), delete=False) as f:
        f.write(text)
    os.replace(f.name, path)
