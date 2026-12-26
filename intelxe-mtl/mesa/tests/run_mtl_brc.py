"""Build the CPU-only ANV probe using a configured macOS Mesa build's headers."""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="trusted Meson build with generated video headers")
    parser.add_argument("--baseline", action="store_true", help="expect unpatched MTL rate control (no 0111)")
    args = parser.parse_args()
    build = args.build.resolve()
    extra = ["-DANV_PROBE_BASELINE=1"] if args.baseline else []
    commands = json.loads((build / "compile_commands.json").read_text())
    probe = Path(__file__).resolve().with_name("mtl_brc_host.c")
    with tempfile.TemporaryDirectory() as tmp:
        for gen in (125, 200):
            target = f"ver{gen}.a.p/genX_cmd_video_enc.c.o"
            row = next(c for c in commands if c["output"].endswith(target))
            cwd = Path(row["directory"])
            anv = (cwd / row["file"]).resolve().parent
            command = shlex.split(row["command"])
            # Meson appends the per-object dependency, output and source arguments.
            flags = command[:command.index("-MD")]
            exe = Path(tmp) / f"mtl-brc-{gen}"
            subprocess.run([
                *flags, *extra, "-O1", f"-I{anv}", probe, anv / "anv_video_brc_tables.c",
                anv.parents[1] / "vulkan/runtime/vk_video.c", "-Wl,-dead_strip", "-o", exe,
            ], cwd=cwd, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    main()
