"""Shared output boundaries for the two workspace launchers."""
from pathlib import Path

FROZEN = ("Snapdragon-Hackintosh", "hackintosh-matebook14-tahoe",
          "mtl-scheduler-lab", "qos-study")
SYSTEM = ("/System", "/Library", "/Volumes", "/usr", "/bin", "/sbin", "/etc", "/dev")


def guard_output(target, root, label, extra=()):
    resolved = target.expanduser().resolve()
    if any(part.casefold().startswith("efi-backup") for part in resolved.parts):
        raise ValueError(f"refusing {label} inside read-only backup path: {resolved}")

    # Compare absent paths too, and preserve inode checks for filesystem aliases.
    protected = [root / name for name in FROZEN] + list(map(Path, SYSTEM)) + list(extra)
    names = set()
    identities = set()
    for path in protected:
        names.add(str(path).casefold())
        names.add(str(path.resolve()).casefold())
        try:
            stat = path.stat()
        except FileNotFoundError:
            continue
        identities.add((stat.st_dev, stat.st_ino))
    if resolved in (Path("/"), root) or str(resolved).casefold() == str(root).casefold():
        raise ValueError(f"refusing {label} at root: {resolved}")
    for parent in (resolved, *resolved.parents):
        if str(parent).casefold() not in names:
            try:
                stat = parent.stat()
            except FileNotFoundError:
                continue
            if (stat.st_dev, stat.st_ino) not in identities:
                continue
        raise ValueError(f"refusing {label} inside protected/frozen directory {parent}: {resolved}")
    return resolved
