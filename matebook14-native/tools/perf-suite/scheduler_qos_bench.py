import json, subprocess, tempfile, argparse
from pathlib import Path

a = argparse.ArgumentParser()
a.add_argument("--quick", action="store_true")
a.add_argument("--json", action="store_true")
args = a.parse_args()
with tempfile.TemporaryDirectory(dir="/tmp", prefix="matebook14-native-qos-") as tmp:
    exe = Path(tmp) / "placement"
    subprocess.run(
        ["clang", "-O2", Path(__file__).with_name("placement.c"), "-o", exe], check=True
    )
    data = json.loads(subprocess.check_output([exe, "200" if args.quick else "3000"]))
    times = sorted(data.pop("rtt_ns"))
    data["pipe_rtt_p99_us"] = times[(99 * len(times) + 99) // 100 - 1] / 1000
    data["ui_residency"] = data["ui_p"] / len(times)
    data["spill_penalty"] = 0.2 * data["bg_p"] / len(times)
    data["remove_hctput"] = data["ui_residency"] - data["spill_penalty"] < 0.95
    print(json.dumps(data))
