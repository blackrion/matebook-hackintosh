# SPDX-License-Identifier: MIT
"""Compare reference then candidate. No parity verdict."""
import argparse
import json
import sys

if __package__:
    from .baseline import load, validate
else:
    from baseline import load, validate

LEGACY = {"com.nullmoth.NMXAccel", "com.nullmoth.NMXAGDC", "com.nullmoth.NVRM",
          "io.github.yusufklncc.IntelXe", "io.github.yusufklncc.IntelXeFB"}
EVENTS = ("vbl_miss", "color_unhandled", "fallback_wakeups", "missed_irq")


def window(data):
    a, b = data["start"], data["end"]
    if not a["boot"] or a["boot"] != b["boot"]:
        return {}
    result = {}
    for key in (*EVENTS, "vbl_checked"):
        if None not in (a[key], b[key]) and b[key] >= a[key]:
            result[key] = b[key] - a[key]
    if result.get("vbl_checked") and 0 <= result.get("vbl_miss", -1) <= result["vbl_checked"]:
        result["miss_fraction"] = result["vbl_miss"] / result["vbl_checked"]
    return result


def compare(reference, candidate, mode="ab"):
    validate(reference)
    validate(candidate)
    changes, missing, regressions = [], [], []

    def diff(path, a, b):
        if a is None or b is None:
            missing.append(dict(path=path, status="MISSING_REFERENCE" if a is None else "MISSING_CANDIDATE"))
        elif isinstance(a, dict):
            for key in sorted(a.keys() | b.keys()):
                diff(path + "." + key, a.get(key), b.get(key))
        elif isinstance(a, list):
            for i in range(max(len(a), len(b))):
                diff(f"{path}[{i}]", a[i] if i < len(a) else None, b[i] if i < len(b) else None)
        elif a != b:
            changes.append(dict(path=path, before=a, after=b))

    def normalized(data):
        rows = data["identity"]["kexts"]
        bundles = {r["bundle"]: r["uuid"] for r in rows} if rows else None
        return dict(data, identity=dict(data["identity"], kexts=bundles),
                    **{k: {field: v for field, v in data[k].items() if field != "raw"}
                       for k in ("start", "end")})

    a, b = normalized(reference), normalized(candidate)
    diff("$", a, b)
    old, new = a["identity"]["kexts"], b["identity"]["kexts"]
    if mode == "ab" and old and new:
        regressions.extend(sorted((new.keys() - old.keys()) & LEGACY))
    left, right = window(reference), window(candidate)
    for key in (*EVENTS, "vbl_checked", "miss_fraction"):
        diff("window." + key, left.get(key), right.get(key))
    if mode == "ab":
        for key in EVENTS:
            metric = "miss_fraction" if key == "vbl_miss" else key
            if metric in left and metric in right and right[metric] > left[metric]:
                regressions.append(key)
    return dict(mode=mode, changes=changes, missing=missing, regressions=regressions,
                added_kexts=sorted(new.keys() - old.keys()) if old and new else None,
                removed_kexts=sorted(old.keys() - new.keys()) if old and new else None,
                reference_errors=reference["errors"], candidate_errors=candidate["errors"],
                reference_window=left, candidate_window=right,
                same_build=bool(a["environment"]["build"] and
                                a["environment"]["build"] == b["environment"]["build"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference")
    parser.add_argument("candidate")
    parser.add_argument("--mode", choices=["ab", "mac"], default="ab")
    args = parser.parse_args()
    result = compare(load(args.reference), load(args.candidate), args.mode)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    sys.exit(int(bool(result["regressions"])))
