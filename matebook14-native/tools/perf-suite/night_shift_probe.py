"""Read CoreBrightness and driver counters without toggling the display."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
import probe_manifest as probes


def _build_probe(tmp):
    src = TOOLS / probes.source_path("night_shift")
    try:
        from hacktion_lib.probes import _cached_native_probe, default_probe_cache_dir
        rc, exe = _cached_native_probe(src, default_probe_cache_dir())
        if rc != 0:
            raise subprocess.CalledProcessError(rc, probes.compile_command(src, exe))
        return exe
    except ImportError:
        exe = Path(tmp) / probes.product(src)
        subprocess.run(
            probes.compile_command(src, exe),
            check=True,
            env=dict(os.environ, TMPDIR=tmp, CLANG_MODULE_CACHE_PATH=tmp),
        )
        return exe


def delta(before, after):
    changes = {}
    for key in ("agdc_answers", "accel_loads", "accel_fail"):
        a, b = before.get(key), after.get(key)
        changes[key] = b - a if type(a) is int and type(b) is int and b >= a else None
    observed = (all(s.get("supported") is True and s.get("agdc_gamma") == 1
                    and s.get("accel_gamma") == 1 and (s.get("pipe_a_gamma_size") or 0) > 0
                    and type(s.get("enabled")) is bool for s in (before, after))
                and before["enabled"] != after["enabled"]
                and (changes["accel_loads"] or 0) > 0 and changes["accel_fail"] == 0)
    return dict(before=before, after=after, delta=changes, toggle_and_load_observed=observed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--snapshot", action="store_true")
    mode.add_argument("--delta", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="night-shift-") as tmp:
        exe = _build_probe(tmp)
        before = json.loads(subprocess.check_output([exe]))
        if args.snapshot:
            print(json.dumps(before))
            return
        print("请手动切换夜览，待色温稳定后按回车。", file=sys.stderr)
        input()
        report = delta(before, json.loads(subprocess.check_output([exe])))
        print(json.dumps(report))
        raise SystemExit(int(not report["toggle_and_load_observed"]))


if __name__ == "__main__":
    main()
