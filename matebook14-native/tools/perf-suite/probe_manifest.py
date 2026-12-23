"""Probe sources relative to tools/. Also embedded in the standalone collector."""
from pathlib import Path

SOURCES = {
    "compute": "perf-suite/mps_vision_probe.m",
    "ipc": "perf-suite/placement.c",
    "memory": "perf-suite/cpu_mem_bw.c",
    "pixel": "perf-suite/metal_pixel_regression.m",
    "gpu": "perf-suite/gpu_uma_bw.m",
    "audio": "perf-suite/coreaudio_rt_probe.m",
    "video": "perf-suite/vt_roundtrip.m",
    "drag": "frame-pacing/native_window_drag.m",
    "startup": "perf-suite/scroll_burst_120hz.m",
    "hid": "perf-suite/hid_trackpad_probe.m",
    "context": "perf-suite/mac_context.m",
    "night_shift": "perf-suite/night_shift_probe.m",
}
BASELINE = ("ipc", "memory", "pixel", "gpu", "audio", "video", "video_metal", "drag")
GATE = ("startup", "pixel", "gpu", "audio", "hid")
COMPILER = "clang"
FLAGS = ("-O3", "-Wall", "-Werror", "-fblocks", "-Wno-unused-function")
FRAMEWORKS = ("Cocoa", "Metal", "CoreImage", "QuartzCore", "CoreVideo", "CoreAudio",
              "IOSurface", "IOKit", "VideoToolbox", "CoreMedia")


def source_path(key):
    return Path(SOURCES["video" if key == "video_metal" else key])


def product(src):
    return src.stem


def compiler_args(src):
    # Keep Clang's default C/Objective-C dialect on the target SDK.
    return [COMPILER, *FLAGS] + (["-fobjc-arc"] if src.suffix == ".m" else [])


def compile_command(src, out):
    command = compiler_args(src)
    if src.suffix == ".m":
        extra = ("MetalPerformanceShaders", "Vision") if src.name == source_path("compute").name else ()
        for lib in FRAMEWORKS + extra:
            command.extend(("-framework", lib))
    return [*command, src, "-o", out]
