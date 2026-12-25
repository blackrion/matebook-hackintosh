"""Shared read-only system parsing helpers (AMFI boot-args and batched sysctl)."""
from __future__ import annotations

from collections.abc import Iterable


def amfi_relaxed_flags(args: str | None) -> list[str] | None:
    """Return active AMFI relaxation tokens from boot-args, or None if unknown/unparseable."""
    if args is None:
        return None
    flags: list[str] = []
    for word in args.split():
        key, _, value = word.partition("=")
        if key in (
            "amfi",
            "amfi_get_out_of_my_way",
            "amfi_allow_any_signature",
            "amfi_unrestrict_task_for_pid",
        ):
            try:
                number = int(value, 0)
            except ValueError:
                return None
            if key == "amfi":
                number &= 0x83
            if number:
                flags.append(word)
    return flags


def parse_sysctl_batch_output(text: str, keys: Iterable[str]) -> dict[str, str]:
    """Parse multiline `sysctl -i <k1> <k2> ...` stdout, returning only keys observed."""
    key_set = set(keys)
    if not key_set or not text:
        return {}
    parsed: dict[str, str] = {}
    current: str | None = None
    buf: list[str] = []
    for line in text.splitlines():
        matched_key: str | None = None
        val_start = 0
        for sep in (": ", ":", " = "):
            idx = line.find(sep)
            if idx > 0:
                cand = line[:idx]
                if cand in key_set:
                    matched_key = cand
                    val_start = idx + len(sep)
                    break
        if matched_key is not None:
            if current is not None:
                parsed[current] = "\n".join(buf).strip()
            current = matched_key
            buf = [line[val_start:]]
        elif current is not None:
            buf.append(line)
    if current is not None:
        parsed[current] = "\n".join(buf).strip()
    return parsed
