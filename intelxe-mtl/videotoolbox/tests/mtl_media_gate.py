#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""IntelXe Meteor Lake VideoToolbox gate. No FFmpeg headers, installation or privileges.

Run with --quick for a shorter 1080p check. Use --stack DIR for the output of
build-stack.sh, with explicit in-process registration and dyld image checks.
Exit 0 for a complete pass, 1 for failed evidence, 2 for unavailable prerequisites,
3 for measured capability or parity gaps. JSON goes to stdout and report.json.
"""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = Path("/tmp/xe-wave2-track-d")
INSTALLED = Path("/Library/GPUBundles/nvmtl")
FOURCC = {"h264": "avc1", "hevc": "hvc1", "av1": "av01", "vp9": "vp09"}
ENCODES = ("h264-vbr", "h264-cbr", "hevc-vbr", "hevc-cbr", "hevc10-vbr", "av1-vbr")
DECODES = ("h264", "hevc", "hevc10", "av1", "av1-10", "vp9", "vp9-10")
MODES = ("copy:2", "import:2", "copy:4", "import:4")
PATTERNS = ("gradient", "noise", "text", "scroll")
SOURCE = {
    8: ("e2e75890110b6df7", "61a21567180e81c0", "ce9f0e1413ddfa43", "3d5ceebc5d31df43"),
    10: ("e14ba1a4c9734bd3", "4a5b0d3d61b1fa93", "0bdff597aecb4373", "4afc2a63bb97f715"),
}
# README, M1 Pro, macOS 27.0.1. 120 frames x four patterns. No M1 AV1/decode numbers.
M1 = {
    "h264-vbr": (41.22, 42.28, -29.0), "h264-cbr": (42.18, 43.08, 2.8),
    "hevc-vbr": (41.19, 42.58, -42.1), "hevc-cbr": (42.24, 43.46, -0.3),
    "hevc10-vbr": (41.10, 42.58, -46.6),
}
HDR = "33c286c41d4c0bb884d03e803d1340420098968000000032"
# variant, pixel format, expected CICP, FFmpeg primaries/transfer/matrix
COLORS = {
    "p3": ("h264", "420f", "12/13/1", "smpte432", "iec61966-2-1", "bt709"),
    "pq": ("hevc10", "x420", "9/16/9", "bt2020", "smpte2084", "bt2020nc"),
    "hlg": ("hevc10", "xf20", "9/18/9", "bt2020", "arib-std-b67", "bt2020nc"),
}


class EvidenceError(Exception):
    pass


class ResetError(EvidenceError):
    pass


def require(ok, reason):
    if not ok:
        raise EvidenceError(reason)


def one(pattern, text, reason):
    hits = re.findall(pattern, text, re.M)
    require(len(hits) == 1, reason)
    return hits[0]


def positive(value):
    number = float(value)
    require(math.isfinite(number) and number > 0, f"invalid positive metric {value}")
    return number


def snapshot(text):
    """Only named cumulative fields. TDR checks and the literal 5000 ms are not resets."""
    tdr = one(r"^TDR: (.+)$", text, "missing TDR counters")
    recovery = one(r"^recovery \([^)]+\): (.+)$", text, "missing recovery counters")
    video = one(r"^video queues: .*user interrupts (.+)$", text, "missing VCS counters")
    interrupts = re.findall(r"VCS\d+ (\d+)", video)
    require(interrupts, "missing video interrupts")
    # A watchdog can ban one queue without a GT reset or a TDR 'queues banned' increment.
    bans, watchdog = one(r"^jobs: .*\bbans (\d+) \(watchdog (\d+)\)", text, "missing job ban counters")
    result = {"vcs": sum(map(int, interrupts)), "job_bans": int(bans), "watchdog_bans": int(watchdog)}
    for name, label, line in (
        ("gt", "GT resets", tdr), ("guc", "GuC context resets", tdr),
        ("banned", "queues banned", tdr), ("faults", "page faults", tdr),
        ("cat", "CAT errors", recovery), ("primary", "GuC context resets of a primary engine", recovery),
        ("stuck", "GT resets for a job stuck after one", recovery),
        ("unstarted", r"for a job never started in \d+ ms", recovery),
    ):
        result[name] = int(one(label + r" (\d+)\b", line, f"missing {name} counter"))
    return result


def check_counters(before, after):
    changed = {k: after[k] - v for k, v in before.items() if k != "vcs" and after[k] != v}
    if changed or after["vcs"] < before["vcs"]:
        raise ResetError(f"reset/fault counters changed or restarted {changed}")


def check_images(text, stack, *plugins):
    # Also reject a second image of the same name loaded from the system.
    images = re.findall(r"^dyld\[\d+\]: (?:<[^>]+> )?(/.+\.dylib)$", text, re.M)
    for name in (*plugins, "libavcodec.63", "libavutil.61", "libvulkan_intel"):
        leaf = name + ".dylib"
        expected = (INSTALLED if name == "libvulkan_intel" else stack) / leaf
        found = [Path(p) for p in images if p.endswith("/" + leaf)]
        require(found == [expected], f"expected only {expected}, loaded {found}")


def encode_identity(text, variant, code, stack=None):
    codec = variant.removesuffix("10")
    if stack:
        plugins = ("libintelxevenc", "libintelxeav1dec") if codec == "av1" else ("libintelxevenc",)
        check_images(text, stack, *plugins)
        require(f"IntelXeVEnc_Register ({stack}/libintelxevenc.dylib)" in text, "no local encoder registration")
    else:
        require("Metal:" in text and "[Intel" in text, "no Intel Metal device")
    require(f"encoder: io.github.yusufklncc.intelxe.videoencoder.{codec} (hardware yes)" in text,
            "IntelXe hardware encoder inactive")
    rejected = re.findall(r"^RATE rejected pattern=\S+ property=(\w+) status=(-?\d+)$", text, re.M)
    require(not re.search(r"^(set |PrepareToEncodeFrames -> )", text, re.M), "VT property or preparation failed")
    if rejected:
        require(code == 3 and "RESULT: frames ok, rate rejected" in text and
                all(status == "-12900" for _, status in rejected), f"unexpected property errors {rejected}")
        return -12900
    require(code == 0 and "RESULT: ok" in text, f"vtencq exit {code}")
    return 0


def parse_encode(text, code, case, quick, stack=None):
    variant, mode = case.split("-")
    if mode == "hdr10":
        mode = "vbr"
    frames, patterns = (30, ("scroll",)) if quick else (120, PATTERNS)
    depth = 10 if variant.endswith("10") else 8
    target = 6000 if variant == "av1" else 8000
    rejected = encode_identity(text, variant, code, stack)
    if stack:
        stats = re.findall(r"^ +stream [0-9a-f]{16} \| .*? frames=(\d+) out=(\d+) bytes=\d+ errors=(\d+) ", text, re.M)
        require(stats == [(str(frames), str(frames), "0")] * len(patterns), "local encoder stats incomplete")
    require(f"1920x1080 {depth}-bit, {frames} frames per pattern at 30 fps, {mode.upper()} {target} kbit/s" in text,
            "wrong encode configuration")
    if rejected:
        prop = "ConstantBitRate" if mode == "cbr" else "AverageBitRate"
        require(re.findall(rf"^RATE rejected pattern=(\w+) property={prop} status=-12900$", text, re.M)
                == list(patterns), "inconsistent rate-control capability")
    rows = {}
    for name in (*patterns, "all"):
        fields = one(rf"^{name}\s+(.+)$", text, f"missing or duplicate {name} row").split()
        total = name == "all"
        count = frames * (len(patterns) if total else 1)
        require(len(fields) == (12 if total else 14) and fields[0] == f"{count}/{count}", f"{name} frame count")
        require(fields[10:12] == ["0", "0"] if total else fields[11:13] == ["0", "0"], f"{name} errors or drops")
        if not total:
            require(fields[10] == ("hw" if variant == "av1" else "sw"), f"{name} wrong round-trip decoder")
            if not quick:
                require(fields[-1] == SOURCE[depth][PATTERNS.index(name)], f"{name} source mismatch")
        y, u, v, avg, minimum = map(positive, fields[5:10])
        require(y >= (30 if total else 25) and max(y, u, v, avg, minimum) <= 100, f"{name} invalid/low PSNR")
        kbps = int(positive(fields[2]))
        pct = float(fields[3].removesuffix("%"))
        require(abs(pct - (kbps / target - 1) * 100) < 0.1, f"{name} inconsistent bitrate")
        rows[name] = dict(kbps=kbps, rate_pct=pct, fps=positive(fields[4]), y=y, avg=avg)
    row = dict(case=case, frames=count, target_kbps=target, rate_status=rejected,
               decoder="hw" if variant == "av1" else "sw", **rows.pop("all"), patterns=rows)
    if not quick and case in M1:
        y, avg, rate = M1[case]
        row.update(m1_y=y, m1_avg=avg, m1_rate_pct=rate)
        if not rejected:
            row.update(delta_y=round(row["y"] - y, 2), delta_avg=round(row["avg"] - avg, 2))
    return row


def rate_gap(row, quick):
    if row["rate_status"]:
        return f"{row['case']} target rejected ({row['rate_status']})"
    if quick:
        return None
    # Synthetic inputs can undershoot VBR substantially. Flag gross overshoot
    # and sustained CBR misses, independently of the round-trip quality check.
    cbr = row["case"].endswith("-cbr")
    if (cbr and abs(row["rate_pct"]) > 10) or (not cbr and row["rate_pct"] > 100):
        return f"{row['case']} measured rate {row['rate_pct']:+.1f}%"


def parse_upload(text, code, variant, frames, stack=None):
    rejected = encode_identity(text, variant, code, stack)
    if rejected:
        require(text.count("RATE rejected pattern=scroll property=AverageBitRate status=-12900") == len(MODES),
                "upload modes used different rate-control capabilities")
    streams, modes = set(), {}
    for mode in MODES:
        method, depth = mode.split(":")
        stream, stats = one(rf"^\s*{mode}\s+stream ([a-f0-9]{{16}}) \| (.+)$", text, f"missing {mode} stats")
        streams.add(stream)
        stats = dict(re.findall(r"(\w+)=(\S+)", stats))
        require(stats.get("upload") == method and stats.get("async") == depth, f"{mode} ignored")
        require(stats.get("frames") == stats.get("out") == str(frames) and
                stats.get("errors") == stats.get("fallback") == "0", f"{mode} errors or fallback")
        imported = frames if method == "import" else 0
        require(stats.get("imported") == str(imported), f"{mode} did not use requested path")
        cpu = one(rf"^\s*{mode} process_cpu_ms_per_frame=([\d.]+)$", text, f"missing {mode} CPU")
        fps = one(rf"^{mode}\s+{frames}/{frames}\s+\d+\s+\d+\s+[+-][\d.]+%\s+([\d.]+)\s+\(not decoded\)\s+0$",
                  text, f"invalid {mode} summary")
        modes[mode] = dict(fps=positive(fps), cpu_ms=positive(cpu), imported=imported, stream=stream)
    identical = len(streams) == 1
    expected = "bit-identical streams in every mode" if identical else "streams DIFFER between modes"
    require(f"UPLOAD: {expected}" in text, "stream hashes disagree with the A/B summary")
    return dict(variant=variant, frames=frames, rate_status=rejected, identical=identical, modes=modes)


def parse_decode(text, codec, size, n, stack=None):
    if stack:
        check_images(text, stack, "libintelxeav1dec")
    else:
        require("metal: Intel" in text, "no Intel Metal device")
    require(f"session ({FOURCC[codec]}, hardware required) -> 0, using hardware yes" in text,
            "hardware session inactive")
    line = one(r"^DECODER (.+)$", text, "no IntelXe decoder statistics")
    stats = dict(re.findall(r"(\w+)=(\S+)", line))
    label = "H.264" if codec == "h264" else codec.upper()
    require(line.startswith(f"{label} {size} ") and stats.get("frames") == str(n) and stats.get("errors") == "0" and
            stats.get("path") in ("direct", "direct>libavcodec", "libavcodec"), "decoder output incomplete")
    count, errors, sent, wall, cpu = one(
        r"^RESULT frames (\d+) errors (\d+) samples (\d+) wall_ms ([\d.]+) ms_per_frame [\d.]+ cpu_pct (\d+)$",
        text, "missing decoder result")
    require(count == sent == str(n) and errors == "0", "lost/dropped frames")
    opened, closed = one(r"^LIFETIME open_ms (\d+\.\d+) close_ms (\d+\.\d+)$", text,
                         "missing decoder lifetime telemetry (rebuild vtdec)")
    # The 1 s threshold is a local stall guard. It is independent of the
    # throughput window and catches a stalled release even on older kernels.
    require(float(closed) < 1000, f"decoder teardown stalled for {closed} ms")
    return dict(path=stats["path"], fps=round(n * 1000 / positive(wall), 1), cpu_pct=int(cpu),
                open_ms=float(opened), decode_ms=float(wall), close_ms=float(closed))


def match_frames(text, reference, size, fmt, n):
    w, h = map(int, size.split("x"))
    expected_size = w * h * 3 // 2 * (2 if fmt.startswith("x") else 1)
    sw = []
    for line in reference.splitlines():
        if not line or line.startswith("#"):
            continue
        f = [s.strip() for s in line.split(",")]
        require(len(f) == 6 and f[0] == "0" and int(f[2]) == len(sw) and int(f[4]) == expected_size and
                re.fullmatch("[0-9a-f]{32}", f[5]), "invalid software framemd5")
        sw.append(f[5])
    frames = re.findall(r"^ *frame (\d+) pts (-?\d+) (\d+x\d+) fmt (\w+) Y\[0\]=\d+ md5 ([0-9a-f]{32})$", text, re.M)
    require(len(sw) == len(frames) == n and sorted(int(f[0]) for f in frames) == list(range(1, n + 1)),
            "incomplete or duplicate frame checksums")
    require(all(f[2] == size and f[3] == fmt for f in frames), "wrong output dimensions or range/depth")
    # H.264/HEVC arrive in decode order. The generated clips have constant presentation cadence.
    ordered = sorted((int(f[1]), f[4]) for f in frames)
    pts = [p for p, _ in ordered]
    require(pts[0] >= 0 and len(set(pts)) == n and len({b - a for a, b in zip(pts, pts[1:])}) <= 1,
            "missing, duplicate or discontinuous PTS")
    for i, ((_, actual), expected) in enumerate(zip(ordered, sw)):
        require(actual == expected, f"MD5 mismatch at display frame {i}: {actual} vs {expected}")
    return len(ordered)


def read_metadata(text, frames=1):
    values = re.findall(
        r"^METADATA primaries=(\d+) transfer=(\d+) matrix=(\d+) sar=(\d+/\d+) mdcv=(\S+) clli=(\S+)$",
        text, re.M)
    require(len(values) == frames and len(set(values)) == 1, "missing or changing frame metadata")
    p, t, m, sar, md, cl = values[0]
    return dict(cicp=f"{p}/{t}/{m}", sar=sar, mdcv=md, clli=cl)


def check_hdr10_stream(probe, data, keys):
    """Check the elementary stream independently of the CM format description."""
    streams = probe.get("streams", [])
    expected = dict(profile="Main 10", pix_fmt="yuv420p10le", color_primaries="bt2020",
                    color_transfer="smpte2084", color_space="bt2020nc", sample_aspect_ratio="4:3")
    require(len(streams) == 1 and expected.items() <= streams[0].items(), "incorrect Main10 VUI or SAR")
    # vtencq dumps a four-byte start code per NAL. Check the actual prefix SEI
    # on every random-access picture, even if a decoder would retain the first.
    messages = bytes.fromhex("8918" + HDR + "900403e8019080")
    found, pending = 0, False
    for nal in data.split(b"\0\0\0\1")[1:]:
        require(len(nal) >= 2, "truncated HEVC NAL")
        kind = (nal[0] >> 1) & 63
        if kind == 39:
            payload = nal[2:].replace(b"\0\0\3", b"\0\0")
            require(not pending and payload == messages, "incorrect HDR10 prefix SEI")
            pending = True
        elif kind < 32:
            require(pending == (16 <= kind <= 23), "missing or misplaced HDR10 prefix SEI")
            found += int(pending)
            pending = False
    require(not pending and found == keys, f"expected {keys} HDR10 keyframes, got {found}")
    return found


def av1_software_check(text, n):
    # This FFmpeg build sometimes exits zero after a temporal-unit parse error.
    frames = len(re.findall(r"^0,.*[0-9a-f]{32}$", text, re.M))
    problems = [re.sub(r"^\[.*? @ 0x[0-9a-f]+\] ", "", line)
                for line in text.splitlines() if line and not line.startswith(("#", "0,"))]
    require(not problems and frames == n, " ".join([f"dav1d {frames}/{n} frames", *problems[:2]]))
    return frames


def command_failure(name, rc, text):
    details = sorted(set(re.findall(r"-12\d{3}\b", text)))
    for label, actual, expected in re.findall(r"^(all|copy:[24]|import:[24])\s+(\d+)/(\d+)", text, re.M):
        if actual != expected:
            details.append(f"{label} {actual}/{expected} frames")
    if "UPLOAD: streams DIFFER" in text:
        details.append("stream hashes differ")
    if not details:
        details = text.strip().splitlines()[-1:]
    return f"{name} exit {rc} ({name}.log) " + ", ".join(details)[:220]


def clip_args(variant, size, n, color=None):
    ten = variant.endswith("10")
    codec = variant.removesuffix("10").rstrip("-")
    pix = "yuv420p10le" if ten else "yuv420p"
    if color:
        _, fmt, cicp, prim, trc, matrix = COLORS[color]
    elif ten:
        fmt, cicp, prim, trc, matrix = "x420", "9/16/9", "bt2020", "smpte2084", "bt2020nc"
    else:
        fmt, cicp, prim, trc, matrix = "420v", "1/1/1", "bt709", "bt709", "bt709"
    rng = "pc" if fmt in ("420f", "xf20") else "tv"
    source = f"testsrc2=size={size}:rate=30,format={pix}" + (",setsar=4/3" if color else "")
    x265 = "log-level=error:pools=4:frame-threads=1:info=0"
    if color == "pq":
        x265 += ":master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,50):max-cll=1000,400"
    elif color == "hlg":
        x265 += ":range=full"
    encoder = {
        "h264": ["libx264", "-preset", "veryfast", "-crf", "21", "-threads", "4"],
        "hevc": ["libx265", "-preset", "ultrafast", "-crf", "24", "-x265-params", x265, "-tag:v", "hvc1"],
        "av1": ["libaom-av1", "-usage", "realtime", "-cpu-used", "8", "-crf", "34", "-b:v", "0",
                "-threads", "4", "-row-mt", "1", "-tiles", "2x2", "-lag-in-frames", "0"],
        "vp9": ["libvpx-vp9", "-deadline", "realtime", "-cpu-used", "6", "-crf", "32", "-b:v", "0",
                "-threads", "4", "-row-mt", "1", "-tile-columns", "1", "-lag-in-frames", "0",
                "-profile:v", "2" if ten else "0"],
    }[codec]
    generate = ["-f", "lavfi", "-i", source, "-frames:v", str(n), "-an", "-c:v", *encoder, "-g", "30",
                "-pix_fmt", pix, "-color_range", rng, "-colorspace", matrix, "-color_primaries", prim,
                "-color_trc", trc, "-movflags", "+write_colr"]
    reference = ["-map", "0:v:0", "-fps_mode", "passthrough"]
    if rng == "pc":
        reference += ["-vf", "scale=in_range=pc:out_range=pc"]
    reference += ["-pix_fmt", "p010le" if ten else "nv12", "-f", "framemd5"]
    return codec, fmt, cicp, generate, reference


def encode_args(variant, cbr, frames, stack=None):
    codec = variant.removesuffix("10")
    registration = ["--lib", stack / "libintelxevenc.dylib"] if stack else ["--metal"]
    if stack and codec == "av1":
        registration += ["--declib", stack / "libintelxeav1dec.dylib"]
    cmd = [*registration, "--codec", codec, "--bitrate", "6000000" if codec == "av1" else "8000000",
           "--decoder", "any" if codec == "av1" else "sw", "--frames", str(frames), "--size", "1920x1080"]
    if variant.endswith("10"):
        cmd.append("--10bit")
    if cbr:
        cmd.append("--cbr")
    return cmd



class Unsupported(Exception):
    pass


class Gate:
    def __init__(self, out, ffmpeg, quick, stack=None):
        self.out, self.ffmpeg, self.quick = out, ffmpeg, quick
        self.stack = stack
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(
            ("INTELXE", "VTDEC_", "VT_INTELXE", "NVMTL_NO_INTELXE", "DYLD_", "FFREPORT"))}
        self.env.update(NVMTL_PROCESS_ENV="1", TMPDIR=str(out), CLANG_MODULE_CACHE_PATH=str(out / "modules"),
                        PYTHONDONTWRITEBYTECODE="1", LC_ALL="C")
        self.report = dict(status="unavailable", mode="quick" if quick else "full", directory=str(out),
                           encode=[], decode=[], upload=[], colors=[], av1_software={}, gaps=[], errors=[])
        self.last = None

    def run(self, name, cmd, accepted=(0,), timeout=120, cwd=None):
        log = self.out / (name + ".log")
        env = self.env
        decoder = cmd[0] == "./vtdec"
        if self.stack and cmd[0] in ("./vtdec", "./vtencq"):
            cmd = [self.stack / cmd[0], *cmd[1:]]
            env = dict(env, DYLD_LIBRARY_PATH=str(self.stack), DYLD_PRINT_LIBRARIES="1")
        started = time.monotonic()
        with log.open("w") as f:
            try:
                rc = subprocess.run(cmd, env=env, cwd=cwd or self.out, stdout=f,
                                    stderr=subprocess.STDOUT, timeout=timeout).returncode
            except subprocess.TimeoutExpired as exc:
                raise EvidenceError(f"{name} timed out after {timeout}s") from exc
        elapsed = round((time.monotonic() - started) * 1000, 3)
        text = log.read_text(errors="replace")
        if decoder:
            row = dict(process_ms=elapsed, exit=rc)
            lifetime = re.search(r"^LIFETIME open_ms (\d+\.\d+) close_ms (\d+\.\d+)$", text, re.M)
            if lifetime:
                row.update(open_ms=float(lifetime[1]), close_ms=float(lifetime[2]))
            self.report.setdefault("decoder_runs", {})[name] = row
        if rc not in accepted:
            why = re.search(r"^(?:VTCompressionSessionCreate|session \().*? -> -(?:12906|12908|12910)\b.*", text, re.M)
            if why:
                raise Unsupported(why[0])
            raise EvidenceError(command_failure(name, rc, text))
        return text, rc

    def counters(self):
        text = subprocess.check_output(["sysctl", "-n", "debug.intelxe.stats"], env=self.env,
                                       text=True, stderr=subprocess.STDOUT, timeout=10)
        now = snapshot(text)
        if self.last is None:
            self.report["before"] = now
        self.report["after"] = now
        if self.last is not None:
            check_counters(self.last, now)
        self.last = now

    def prepare(self):
        repo = HERE.parents[2]
        if (repo / "hacktion").is_file():
            self.run("counters", [repo / "hacktion", "counters"], cwd=repo)
        reg = subprocess.check_output(["ioreg", "-r", "-c", "IntelXe", "-l", "-w0"],
                                      env=self.env, text=True, timeout=10)
        require(re.search(r'"IntelXePlatform"\s*=\s*"8086:7d55: MTL\b', reg, re.I), "expected IntelXe 8086:7D55 MTL")
        self.report["device"] = "8086:7D55"
        self.report["build"] = self.run("os", ["sw_vers", "-buildVersion"])[0].strip()
        self.report["ffmpeg"] = self.run("ffmpeg", [self.ffmpeg, "-version"])[0].splitlines()[0]
        self.report["sha256"] = {}
        for file in ("libintelxeav1dec", "libintelxevenc", "libvulkan_intel", "libavcodec.63", "libavutil.61"):
            lib = INSTALLED if file == "libvulkan_intel" else self.stack or INSTALLED
            self.report["sha256"][file] = hashlib.sha256((lib / (file + ".dylib")).read_bytes()).hexdigest()
        (self.out / "clips").mkdir()
        if self.stack:
            # --lib and Metal registration would compete for the same codec IDs.
            self.report["stack"] = str(self.stack)
            self.run("verify-stack", [HERE.parent / "verify-stack.sh", self.stack])
            self.run("manifest", ["shasum", "-a", "256", "-c", "SHA256SUMS"], cwd=self.stack)
            self.counters()
            return
        for tool in ("vtencq", "vtdec", "vtq"):
            cmd = ["clang", "-arch", "x86_64", "-mmacosx-version-min=15.0", "-O2", "-fobjc-arc",
                   "-Wno-deprecated-declarations", HERE / (tool + ".m"), "-o", tool]
            for fw in ("Foundation", "CoreMedia", "CoreVideo", "VideoToolbox", "Metal", "AVFoundation"):
                cmd += ["-framework", fw]
            self.run("compile-" + tool, cmd)
            self.run("sign-" + tool, ["codesign", "-f", "-s", "-", tool])
        self.counters()
        listing = self.run("encoders", ["./vtencq", "--metal", "--list"])[0]
        self.report["av1_registered_by_default"] = "io.github.yusufklncc.intelxe.videoencoder.av1 " in listing
        self.report["registration"] = {}
        for codec, cc in FOURCC.items():
            text = self.run("query-" + codec, ["./vtq", cc, "--metal"])[0]
            found = (f"intelxe.videodecoder.{codec}.{cc} | hw 1" in text and
                     f"VTIsHardwareDecodeSupported('{cc}') = 1" in text)
            self.report["registration"][codec] = found
            if not found:
                self.report["gaps"].append(f"{codec} hardware registration missing")

    def encode(self, case):
        variant, mode = case.split("-")
        flags = encode_args(variant, mode == "cbr", 30 if self.quick else 120, self.stack)
        if self.quick:
            flags += ["--patterns", "scroll"]
        if variant == "av1":
            flags += ["--dump", str(self.out / "av1-output")]
        if mode == "hdr10":
            flags += ["--hdr10", "--keyint", "30", "--dump", self.out / "hdr10-output"]
        text, rc = self.run("enc-" + case, ["./vtencq", *flags], (0, 3))
        row = parse_encode(text, rc, case, self.quick, self.stack)
        if mode == "hdr10":
            ffprobe = Path(self.ffmpeg).with_name("ffprobe")
            row["hdr10_keyframes"] = 0
            for pattern in row["patterns"]:
                stream = self.out / "hdr10-output" / (pattern + ".hevc")
                cmd = [ffprobe, "-v", "error", "-select_streams", "v:0", "-show_streams", "-of", "json", stream]
                probe = json.loads(self.run("hdr10-" + pattern, cmd)[0])
                row["hdr10_keyframes"] += check_hdr10_stream(probe, stream.read_bytes(), 1 if self.quick else 4)
        self.report["encode"].append(row)
        gap = rate_gap(row, self.quick)
        if gap:
            self.report["gaps"].append(gap)

    def verify_av1(self, pattern):
        # Check the emitted elementary stream even if the VT round trip failed.
        self.report["av1_software"][pattern] = None
        cmd = [self.ffmpeg, "-nostdin", "-v", "error", "-xerror", "-hwaccel", "none",
               "-c:v", "libdav1d", "-i", self.out / "av1-output" / (pattern + ".ivf"),
               "-fps_mode", "passthrough", "-f", "framemd5", "-"]
        text = self.run("av1-sw-" + pattern, cmd)[0]
        self.report["av1_software"][pattern] = av1_software_check(text, 30 if self.quick else 120)

    def upload(self, variant):
        n = 30 if self.quick else 120
        flags = [*encode_args(variant, False, n, self.stack), "--patterns", "scroll", "--ring", "8",
                 "--nodecode", "--upload", ",".join(MODES)]
        text, rc = self.run("uma-" + variant, ["./vtencq", *flags], (0, 3))
        row = parse_upload(text, rc, variant, n, self.stack)
        self.report["upload"].append(row)
        require(row["identical"], "encoded stream hashes differ")

    def decode(self, variant, size, color=None):
        n = 10 if color else 16 if self.quick else 60
        name = "color-" + color if color else f"{variant}-{size}"
        codec, fmt, cicp, generate, reference = clip_args(variant, size, n, color)
        clip = self.out / "clips" / (name + ".mp4")
        md5 = clip.with_suffix(".md5")
        ff = [self.ffmpeg, "-nostdin", "-hide_banner", "-v", "error", "-y"]
        self.run("make-" + name, [*ff, *generate, clip], timeout=240)
        self.run("ref-" + name, [*ff, "-hwaccel", "none", "-i", clip, *reference, md5])
        ref = md5.read_text()
        registration = ["--lib", self.stack / "libintelxeav1dec.dylib"] if self.stack else ["--metal"]
        cmd = ["./vtdec", clip, str(n), *registration, "--async", "--quiet"]
        for bare in ((False, True) if color else (False,)):
            flags = ["--config-only"] if bare else []
            tag = name + ("-config" if bare else "")
            metadata = "--metadata-all" if self.stack else "--metadata"
            text = self.run("hash-" + tag, [*cmd, "--md5", metadata, *flags])[0]
            evidence = parse_decode(text, codec, size, n, self.stack)
            count = match_frames(text, ref, size, fmt, n)
            meta = read_metadata(text, n if self.stack else 1)
            if color:
                expected = dict(cicp=cicp, sar="4/3", mdcv=HDR if color == "pq" else "-",
                                clli="03e80190" if color == "pq" else "-")
                self.report["colors"].append(dict(test=tag, fmt=fmt, matched=count, **meta, correct=meta == expected))
                if meta != expected:
                    self.report["gaps"].append(f"{tag} metadata differs")
                continue
            require(meta["cicp"] == cicp, f"expected CICP {cicp}, got {meta['cicp']}")
            # Never count checksum or reference-generation costs as decoder time.
            speed = parse_decode(self.run("speed-" + name, cmd)[0], codec, size, n, self.stack)
            require(speed["path"] == evidence["path"], "path changed between hash and throughput runs")
            self.report["decode"].append(dict(variant=variant, size=size, fmt=fmt, cicp=cicp,
                                              matched=count, frames=n, **speed))

    def measure(self, label, fn, *args):
        print(label, file=sys.stderr, flush=True)
        try:
            fn(*args)
        except Unsupported as exc:
            self.report["gaps"].append(f"{label} unsupported: {exc}")
        except (EvidenceError, ValueError, OSError) as exc:
            self.report["errors"].append(f"{label}: {exc}")
        finally:
            # Stop all subsequent GPU work on reset or lost telemetry.
            self.counters()

    def execute(self):
        started = time.monotonic()
        prepared = False
        try:
            self.prepare()
            prepared = True
            for case in ENCODES:
                self.measure("Encode " + case, self.encode, case)
            if self.stack:
                self.measure("Encode HEVC Main10 HDR10", self.encode, "hevc10-hdr10")
            if any(a["case"] == "av1-vbr" for a in self.report["encode"]) or any((self.out / "av1-output").glob("*.ivf")):
                for pattern in (("scroll",) if self.quick else PATTERNS):
                    self.measure("AV1 software check " + pattern, self.verify_av1, pattern)
            for variant in ("h264", "hevc", "hevc10", "av1"):
                self.measure("UMA " + variant, self.upload, variant)
            for size in (("1920x1080",) if self.quick else ("1920x1080", "3840x2160")):
                for variant in DECODES:
                    self.measure(f"Decode {variant} {size}", self.decode, variant, size)
            for color, (variant, *_) in COLORS.items():
                self.measure("Color " + color, self.decode, variant, "640x360", color)
            require(self.report["after"]["vcs"] > self.report["before"]["vcs"], "no video interrupts observed")
        except (EvidenceError, OSError, subprocess.SubprocessError) as exc:
            self.report["errors"].append(str(exc))
        self.report["seconds"] = round(time.monotonic() - started, 2)
        if self.report["errors"]:
            self.report["status"] = "failed" if prepared else "unavailable"
            return 1 if prepared else 2
        self.report["status"] = "gaps" if self.report["gaps"] else "passed"
        return 3 if self.report["gaps"] else 0



def markdown(r):
    lines = [f"# Meteor Lake VideoToolbox — {r['status']} ({r['mode']})", "",
             f"{r.get('device', 'unverified')} · macOS build {r.get('build', '?')} · {r['seconds']} s"]
    if "before" in r:
        delta = {k: r["after"][k] - v for k, v in r["before"].items()}
        lines += ["", "Counter deltas  " + "  ".join(f"`{k}={v}`" for k, v in delta.items())]
    if r.get("decoder_runs"):
        runs = r["decoder_runs"]
        slowest = max(runs, key=lambda k: runs[k]["process_ms"])
        slow = runs[slowest]
        lines += ["", f"Slowest decoder process was {slowest} at {slow['process_ms']} ms, "
                  f"including {slow.get('open_ms', '?')} ms opening and {slow.get('close_ms', '?')} ms closing.",
                  "The fps column measures decoding only."]
    if r["errors"] or r["gaps"]:
        lines += ["", "## Findings", ""]
        lines += ["- " + " ".join(msg.split()) for msg in r["errors"] + r["gaps"]]
    lines += ["", "## Hardware encode", "",
              "PSNR-Y / weighted average in dB. M1 Pro values only for the matched four-pattern run.",
              "An unsupported target reports the observed stream, with no rate comparison.", "",
              "| Request | Frames | kbit/s | Rate Δ | fps | MTL | M1 Pro | M1 rate Δ | Y Δ |",
              "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for a in r["encode"]:
        rate = f"rejected {a['rate_status']}" if a["rate_status"] else f"{a['rate_pct']:+.1f}%"
        ref = f"{a['m1_y']:.2f} / {a['m1_avg']:.2f}" if "m1_y" in a else "—"
        ref_rate = f"{a['m1_rate_pct']:+.1f}%" if "m1_rate_pct" in a else "—"
        delta = f"{a['delta_y']:+.2f}" if "delta_y" in a else "—"
        lines.append(f"| {a['case']} | {a['frames']} | {a['kbps']} | {rate} | {a['fps']:.1f} | "
                     f"{a['y']:.2f} / {a['avg']:.2f} | {ref} | {ref_rate} | {delta} |")
    for a in r["encode"]:
        if "hdr10_keyframes" in a:
            lines += ["", f"Verified Main10 PQ / BT.2020, SAR 4:3 and HDR10 prefix SEI on {a['hdr10_keyframes']} keyframes."]
    if r["av1_software"]:
        counts = ", ".join(f"{p} {n if n is not None else 'failed'}" for p, n in r["av1_software"].items())
        lines += ["", f"Independent dav1d check of the AV1 output — {counts}."]
    lines += ["", "## Hardware decode", "", "No matching M1 Pro decode reference is available.", "",
              "| Stream | Size | Format | Path | MD5 | fps | Process CPU |",
              "|---|---|---|---|---:|---:|---:|"]
    for d in r["decode"]:
        lines.append(f"| {d['variant']} | {d['size']} | {d['fmt']} | {d['path']} | "
                     f"{d['matched']}/{d['frames']} | {d['fps']:.1f} | {d['cpu_pct']}% |")
    lines += ["", "## UMA upload", "", "Frames/s and process CPU ms/frame, with per-mode checksums in JSON.", "",
              "| Codec | " + " | ".join(MODES) + " | Identical |", "|---|---:|---:|---:|---:|---|"]
    for a in r["upload"]:
        values = [f"{v['fps']:.1f} / {v['cpu_ms']:.3f}" for v in (a["modes"][m] for m in MODES)]
        lines.append(f"| {a['variant']} | " + " | ".join(values) + f" | {'yes' if a['identical'] else 'no'} |")
    color_title = "Every-frame color" if r.get("stack") else "First-frame color"
    lines += ["", "## " + color_title, "", "| Test | Format | MD5 | CICP | SAR | Metadata |",
              "|---|---|---:|---|---|---|"]
    for c in r["colors"]:
        lines.append(f"| {c['test']} | {c['fmt']} | {c['matched']} | {c['cicp']} | "
                     f"{c['sar']} | {'pass' if c['correct'] else 'gap'} |")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true", help="30-frame scroll encode, 16-frame 1080p decode, no M1 deltas")
    local = Path.home() / ".local/bin/ffmpeg"
    parser.add_argument("--ffmpeg", default=str(local) if local.is_file() else shutil.which("ffmpeg") or "ffmpeg")
    parser.add_argument("--stack", type=Path, help="test build-stack.sh output and write reports below that directory")
    args = parser.parse_args()
    stack = args.stack.resolve() if args.stack else None
    if stack and not (stack / "SHA256SUMS").is_file():
        parser.error("--stack must point to a completed build-stack.sh output")
    root = stack or ROOT
    root.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="gate-", dir=root))
    print(f"Artifacts in {out}", file=sys.stderr, flush=True)
    gate = Gate(out, args.ffmpeg, args.quick, stack)
    code = gate.execute()
    data = json.dumps(gate.report, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    (out / "report.json").write_text(data + "\n")
    (out / "report.md").write_text(markdown(gate.report))
    print(data)
    return code


if __name__ == "__main__":
    sys.exit(main())
