"""Probe sources relative to tools/. Also embedded in the standalone collector."""
from pathlib import Path

SOURCES = {
    "cold_first_frame": "perf-suite/metal_cold_first_frame.m",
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
_DEFAULT_FRAMEWORKS = FRAMEWORKS
PROBE_FRAMEWORKS = {
    "metal_cold_first_frame.m": ("Cocoa", "Metal", "IOSurface", "QuartzCore", "CoreImage", "MetalPerformanceShaders"),
    "mps_vision_probe.m": ("Cocoa", "Metal", "QuartzCore", "MetalPerformanceShaders", "Vision"),
    "metal_pixel_regression.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreImage", "CoreGraphics"),
    "gpu_uma_bw.m": ("Foundation", "Metal", "IOSurface", "QuartzCore"),
    "coreaudio_rt_probe.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreAudio"),
    "vt_roundtrip.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "VideoToolbox", "CoreMedia", "CoreVideo"),
    "native_window_drag.m": ("Cocoa", "Metal", "IOSurface", "QuartzCore", "CoreVideo"),
    "scroll_burst_120hz.m": ("Cocoa", "Metal", "IOSurface", "QuartzCore", "CoreImage", "IOKit"),
    "hid_trackpad_probe.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "IOKit"),
    "mac_context.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreGraphics"),
    "night_shift_probe.m": ("Foundation", "IOKit"),
}


def source_path(key):
    return Path(SOURCES["video" if key == "video_metal" else key])


def product(src):
    return src.stem


def compiler_args(src):
    # Keep Clang's default C/Objective-C dialect on the target SDK.
    return [COMPILER, *FLAGS] + (["-fobjc-arc"] if src.suffix == ".m" else [])


def frameworks_for(src):
    if src.suffix != ".m":
        return ()
    if FRAMEWORKS != _DEFAULT_FRAMEWORKS:
        extra = ("MetalPerformanceShaders", "Vision") if src.name == source_path("compute").name else ()
        return FRAMEWORKS + extra
    return PROBE_FRAMEWORKS.get(src.name, FRAMEWORKS)


def compile_command(src, out):
    command = compiler_args(src)
    for lib in frameworks_for(src):
        command.extend(("-framework", lib))
    return [*command, src, "-o", out]
