"""Probe sources relative to tools/. Also embedded in the standalone collector."""
from pathlib import Path

SOURCES = {
    "cold_first_frame": "perf-suite/metal_cold_first_frame.m",
    "compute": "perf-suite/mps_vision_probe.m",
    "ipc": "perf-suite/placement.c",
    "memory": "perf-suite/cpu_mem_bw.c",
    "pixel": "perf-suite/metal_pixel_regression.m",
    "image": "perf-suite/coreimage_reference.m",
    "gpu": "perf-suite/gpu_uma_bw.m",
    "audio": "perf-suite/coreaudio_rt_probe.m",
    "lan": "perf-suite/paired_link.c",
    "msaa": "perf-suite/mtl_companion.c",
    "video": "perf-suite/vt_roundtrip.m",
    "export": "perf-suite/av_export.swift",
    "drag": "frame-pacing/native_window_drag.m",
    "startup": "perf-suite/scroll_burst_120hz.m",
    "scene": "perf-suite/appkit_scene.m",
    "surface": "perf-suite/iosurface_handoff.m",
    "webkit": "perf-suite/webkit_pixels.m",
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
    "coreimage_reference.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreImage", "CoreGraphics"),
    "gpu_uma_bw.m": ("Foundation", "Metal", "IOSurface", "QuartzCore"),
    "coreaudio_rt_probe.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreAudio"),
    "vt_roundtrip.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "VideoToolbox", "CoreMedia", "CoreVideo"),
    "native_window_drag.m": ("Cocoa", "Metal", "IOSurface", "QuartzCore", "CoreVideo", "IOKit"),
    "scroll_burst_120hz.m": ("Cocoa", "Metal", "IOSurface", "QuartzCore", "CoreImage", "IOKit"),
    "appkit_scene.m": ("Cocoa", "QuartzCore", "IOKit"),
    "iosurface_handoff.m": ("Foundation", "Metal", "IOSurface", "QuartzCore"),
    "webkit_pixels.m": ("Cocoa", "WebKit", "IOKit"),
    "hid_trackpad_probe.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "IOKit"),
    "mac_context.m": ("Foundation", "Metal", "IOSurface", "QuartzCore", "CoreGraphics"),
    "night_shift_probe.m": ("Foundation", "IOKit"),
}


def source_path(key):
    return Path(SOURCES["video" if key == "video_metal" else key])


def visible_120hz(data, draws, checks):
    """Only count the probe's own visible window on one awake, unlocked display."""
    v = data.get("visibility")
    return (isinstance(v, dict) and type(draws) is int and draws > 0
            and all(type(v.get(k)) is int for k in ("checks", "awake_unlocked", "draws", "visible", "maximum_hz"))
            and v["checks"] == v["awake_unlocked"] == checks
            and v["draws"] == v["visible"] == draws and v["maximum_hz"] == 120)


def complete_gpu(data, quick):
    n, repetitions = (1 << 20, 3) if quick else (1 << 23, 16)
    return all(type(data.get(key)) is int and data[key] == required for key, required in (
        ("elements", n), ("repetitions", repetitions), ("verified_values", n * 8),
        ("verified_surface_pixels", 512**2)))


def complete_audio(data, seconds):
    if (data.get("synthetic") is not False
            or not all(type(data.get(k)) is int and 0 < data[k] < 65536 for k in ("cycles", "frames"))
            or not all(type(data.get(k)) in (int, float) and 0 < data[k] < 1e7 for k in ("sample_rate", "span_s"))
            or not all(type(data.get(k)) is int and data[k] >= 0 for k in ("overloads", "late"))):
        return False
    period = data["frames"] / data["sample_rate"]
    tolerance = max(.1, 3 * period)
    return (data["span_s"] + tolerance >= seconds
            and (data["late"] > 0 or data["cycles"] * period + tolerance >= seconds))


def product(src):
    return src.stem


def compiler_args(src):
    if src.suffix == ".swift":
        return ["swiftc", "-O", "-parse-as-library", "-warnings-as-errors"]
    if src.name == "mtl_companion.c":
        return [COMPILER, *FLAGS, "-I../intelxe-mtl/external/Vulkan-Headers/include"]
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
